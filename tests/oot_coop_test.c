/* The game side of co-op's progress sync without the game: host/oot_coop.c's reader, classification, apply rules,
   table check, guest calls, gate and switch, cut out of the source by tests/test_oot_coop.py (OOT_COOP_PIECES) and run
   on a made-up flag database in a fake guest memory, with a fake getter and fake setters in place of the game's. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "coop.h"
#include "coop_state.h"
#include "coop_gameplay.h"
#include "coop_players.h"
#include "oot_coop_kit.h"
#include "coop_chat.h"
#include "coop_scenes.h"
#include "coop_owner.h"
#include "../gpu/vk/compat/longshot_env.h"   /* (env_on, env_value_off: the switches' rule, as host/oot_coop.c has it) */

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); failures++; } } while (0)

/* ---- the fake guest: two regions (the game's data around its singleton slots, and a heap) */
typedef struct { uint64_t x[32]; uint64_t pc; } Ctx;
typedef void (*A64Fn)(Ctx *);
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int lock_held;
static int TryAcquireSRWLockExclusive(SRWLOCK *l) { (void)l; return !lock_held; }
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }

static struct { uint64_t base, size; uint8_t *mem; } regions[2] = {{0x84c00000ull, 0x400000, NULL}, {0x10000000ull, 16u << 20, NULL}};
static unsigned stray;   /* reads outside both regions (none expected but the null pointer's page) */
static unsigned null_reads;   /* reads below the guest window's 4 KB (the null pointer's page: a read there is a fault on some hosts); a check reads the difference */
static unsigned guest_reads;
static uint8_t *host_ptr(uint64_t a, uint64_t n) {
    for (int i = 0; i < 2; i++)
        if (a >= regions[i].base && n <= regions[i].size && a - regions[i].base <= regions[i].size - n) return regions[i].mem + (a - regions[i].base);
    return NULL;
}
static void *hos_guest_range(uint64_t a, uint64_t n) { return host_ptr(a, n); }
#define GP(a) ((void *)host_ptr((a), 1))
static uint64_t ld(uint64_t a, unsigned n) {
    guest_reads++;
    uint64_t v = 0;
    const uint8_t *p = host_ptr(a, n);
    if (p) memcpy(&v, p, n);
    else if (a >= 0x1000) stray++;
    else null_reads++;
    return v;
}
static uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; return ld(a, 1); }
static uint64_t recomp_load32(Ctx *c, uint64_t a) { (void)c; return ld(a, 4); }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; return ld(a, 8); }
static void st(uint64_t a, uint64_t v, unsigned n) {
    uint8_t *p = host_ptr(a, n);
    if (!p) { fprintf(stderr, "FAIL: a store outside the fake guest at %#llx\n", (unsigned long long)a); exit(1); }
    memcpy(p, &v, n);
}
static void recomp_store64_sp(Ctx *c, uint64_t a, uint64_t v) { (void)c; st(a, v, 8); }

static uint64_t heap_at = 0x10000000ull;
static uint64_t galloc(uint64_t n) {
    const uint64_t a = heap_at;
    heap_at += (n + 15) & ~15ull;
    if (!host_ptr(a, n)) { fprintf(stderr, "FAIL: the fake heap is full\n"); exit(1); }
    return a;
}

static char logbuf[1 << 16];
static size_t logat;
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (logat < sizeof logbuf) logat += (size_t)vsnprintf(logbuf + logat, sizeof logbuf - logat, fmt, ap);
    va_end(ap);
    if (logat < sizeof logbuf - 1) logbuf[logat++] = '\n', logbuf[logat] = 0;
}
static uint64_t now_ms = 1000000;
static uint64_t coop_now_ms(void) { return now_ms; }
static const char hos_main_build_id[] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";

/* the game's routines: a getter that reads the fake table (or says otherwise: lie), setters that record their calls */
static int lie;
static struct { uint64_t mgr, value, hash, fn; } sets[16];
static int nsets;
static uint64_t entry_lookup(uint64_t mgr, unsigned base, unsigned stride, uint32_t hash);
static void fake_get(Ctx *c) {
    const uint64_t e = entry_lookup(c->x[0], 0x008, 0x18, (uint32_t)c->x[2]);
    st(c->x[1], e ? (ld(e + 0x16, 1) ^ (lie ? 1 : 0)) : 0, 1);
    c->x[0] = e != 0;
    c->x[3] = c->x[4] = 0xdead;   /* (clobbers what a callee may) */
    c->x[31] -= 0x100;
}
static void fake_set_bool(Ctx *c) {
    if (nsets < 16) sets[nsets].mgr = c->x[0], sets[nsets].value = c->x[1], sets[nsets].hash = c->x[2], sets[nsets++].fn = 0x806a2b20;
    c->x[0] = 0, c->x[5] = 0xdead, c->x[30] = 0xbad;
}
static void fake_set_int(Ctx *c) {
    if (nsets < 16) sets[nsets].mgr = c->x[0], sets[nsets].value = c->x[1], sets[nsets].hash = c->x[2], sets[nsets++].fn = 0x80183b70;
    c->x[0] = 0, c->x[5] = 0xdead;
}
static void fake_set_enum(Ctx *c) {
    if (nsets < 16) sets[nsets].mgr = c->x[0], sets[nsets].value = c->x[1], sets[nsets].hash = c->x[2], sets[nsets++].fn = 0x80400980;
    c->x[0] = 0, c->x[5] = 0xdead;
}
/* the game's String64 push (f_8378b9b0): what it is handed, as it reads it: the container (x0) and {text pointer, hash} at x1 */
static struct { uint64_t mgr, arg, sp; uint32_t hash; char text[64]; } pushes[8];
static int npushes;
static void fake_push_string(Ctx *c) {
    if (npushes < 8) {
        pushes[npushes].mgr = c->x[0], pushes[npushes].arg = c->x[1], pushes[npushes].sp = c->x[31];
        pushes[npushes].hash = (uint32_t)ld(c->x[1] + 8, 4);
        const uint64_t text = ld(c->x[1], 8);
        for (unsigned i = 0; i < 63; i++) {
            const uint8_t ch = (uint8_t)ld(text + i, 1);
            pushes[npushes].text[i] = (char)ch;
            if (!ch) break;
        }
        npushes++;
    }
    c->x[0] = 0, c->x[5] = 0xdead, c->x[30] = 0xbad;
}
/* the game's give by name (host/hos_main.c oot_pouch_change, which the magic meter's mend calls): what it is asked and the event status it
   answers (2: given; -1: the pouch is not ready and nothing happened). The test makes the drain's effect itself, by writing the size's entry. */
static struct { char name[40]; int delta; } pouch[16];
static int npouch, pouch_status = 2;
static int oot_pouch_change(Ctx *c, const char *name, int delta) {
    (void)c;
    if (npouch < 16) snprintf(pouch[npouch].name, sizeof pouch[npouch].name, "%s", name), pouch[npouch++].delta = delta;
    return pouch_status;
}
/* the game's equipment refresh (f_82e16c80, EquipmentUser_RefreshKind(eu, kind)): what it is asked (the equipment user in x0, the kind in x1), the answer it
   gives (a bool in x0) and the registers a callee may leave behind, the stack pointer included. refresh_missing: a build without the routine. */
static struct { uint64_t eu, kind; } refreshes[8];
static int nrefresh, refresh_answer = 1, refresh_missing;
static void fake_refresh_kind(Ctx *c) {
    if (nrefresh < 8) refreshes[nrefresh].eu = c->x[0], refreshes[nrefresh].kind = c->x[1];
    nrefresh++;
    c->x[0] = (uint64_t)refresh_answer, c->x[1] = c->x[5] = c->x[19] = c->x[20] = c->x[29] = 0xdead, c->x[30] = 0xbad, c->x[31] -= 0x140;
}
static A64Fn a64_lookup(uint64_t addr) {
    if (addr == 0x82e16c80ull) return refresh_missing ? NULL : fake_refresh_kind;
    return addr == 0x8022d9c0ull ? fake_get : addr == 0x806a2b20ull ? fake_set_bool : addr == 0x80183b70ull ? fake_set_int :
           addr == 0x80400980ull ? fake_set_enum : addr == 0x8378b9b0ull ? fake_push_string : NULL;
}

/* the switch's surroundings: the environment and the options file as the test sets them, the session's hook
   registration recorded, and counters in place of the engine, the scan and the apply */
static const char *env_coop, *env_probe;
static const char *test_getenv(const char *name) {
    return !strcmp(name, "HOS_COOP") ? env_coop : !strcmp(name, "HOS_COOP_PROBE") ? env_probe : NULL;
}
#define getenv test_getenv
static int ini_coop;
static int hos_ini_option(const char *key, int otherwise) { return !strcmp(key, "coop") ? ini_coop : otherwise; }
static struct { int msg, view, tick, remove, players, players_ticks, tick_loaded, tick_open, clock, world, world_ticks, world_open, world_ends, downed; unsigned world_why; CoopViewFn view_fn; } hooks;
int coop_on_message(uint8_t kind, CoopMsgFn fn, void *user) { (void)kind, (void)user; hooks.msg += fn != NULL; return 1; }
int coop_on_view(CoopViewFn fn, void *user) { (void)user; hooks.view++, hooks.view_fn = fn; return 1; }
int coop_on_tick(CoopTickFn fn, void *user) { (void)user; hooks.tick += fn != NULL; return 1; }
int coop_on_remove(CoopRemoveFn fn, void *user) { (void)user; hooks.remove += fn != NULL; return 1; }
static CoopView current_view, accepted_view;
static uint32_t accepted_members;
void coop_view_get(CoopView *out) { *out = current_view; }
void coop_accept_members(const CoopView *v, uint32_t members) {
    if (v) accepted_view = *v;
    else memset(&accepted_view, 0, sizeof accepted_view);
    accepted_members = members;
}
void coop_download_members(const CoopView *v, uint32_t members) { (void)v; (void)members; }
static uint32_t presented_members;
void coop_presence_members(const CoopView *v, uint32_t members) { presented_members = v ? members : 0; }
static int temporary_profile;
static volatile int hos_oot_coop_kit_active;
static volatile int hos_oot_coop_meter_wanted;   /* (host/oot_coop.c: 1 while the room's meter size waits for Link's update to give it) */
static volatile int hos_oot_coop_ocarina_wanted;   /* (host/oot_coop.c: 1 while the game's equipment waits to be asked for the ocarina the room gave) */
int coop_profile_active(void) { return temporary_profile; }
static int hos_oot_hits_active, hits_share;
static void hos_oot_hits_start(void) {}
static void hos_oot_hits_room(const CoopRules *r, int accepted) { hits_share = r && accepted; }
static void hos_oot_hits_frame(const char *area, int playing) { (void)area; (void)playing; }
int hos_oot_current_map(char *out, size_t cap) { (void)out; (void)cap; return 0; }
static int chat_safe, chat_accepted;
static uint32_t chat_members, chat_epoch;
void hos_coop_chat_start(void) {}
static int chat_enabled;
void hos_coop_chat_room(const CoopView *v, const CoopOffer *o, uint32_t mask) {
    chat_accepted = v && v->state == COOP_JOINED && o && o->accepted;
    chat_enabled = chat_accepted && !o->disagree && !o->unidentified;   /* (as host/coop_chat.c's coop_chat_room decides it) */
    chat_members = mask;
    chat_epoch = o ? o->rules.epoch : 0;
}
void hos_coop_chat_scene(int safe) { chat_safe = safe; }
void hos_oot_coop_players_start(void) { hooks.players++; }   /* (host/oot_coop_players.c: the other players' layer) */
void hos_oot_coop_clock_start(void) { hooks.clock++; }   /* (host/oot_coop_clock.c: the shared day and night registers its writer and handler here) */
/* (the same layer's tick: each present that read the flags, with the gate's answer) */
void hos_oot_coop_players_tick(int loaded, int open) { hooks.players_ticks++, hooks.tick_loaded = loaded, hooks.tick_open = open; }
void hos_oot_coop_warp_present(Ctx *c) { (void)c; }
void hos_oot_coop_world_start(void) { hooks.world++; }   /* (host/oot_coop_world.c: the shared world's breakables: started once, ticked at each present) */
void hos_oot_coop_downed_start(void) { hooks.downed++; }   /* (host/oot_coop_downed.c: down but not out: registers its writer and the handler of kind 23, once) */
void hos_oot_coop_world_tick(int open, unsigned why) { hooks.world_ticks++, hooks.world_open = open, hooks.world_why = why; }   /* (each present that read the flags: the gate's answer and why it is closed; a closed gate only makes the world wait) */
void hos_oot_coop_world_end(void) { hooks.world_ends++; }   /* (a hard stop: no save is loaded, or a temporary copy: the world forgets at once) */
static int rules_said, views, scans, applies, probes;
static void read_rules(CoopRules *r, int say) { coop_rules_default(r); rules_said += say; }
static void read_test_aid(void) {}
static void view_changed(const CoopView *v) { (void)v; views++; }
static void on_message(int from, const uint8_t *bytes, size_t n, void *user) { (void)from, (void)bytes, (void)n, (void)user; }
static void on_tick(uint64_t now, void *user) { (void)now, (void)user; }
static int on_remove(int member, void *user) { (void)member, (void)user; return 0; }
static int ensure_engine(void) { return 1; }
static void temporary_kit_present(Ctx *c, uint64_t mgr, int open) { (void)c; (void)mgr; (void)open; }
static void run_test_aid(Ctx *c, uint64_t m) { (void)c, (void)m; }
static void probe(Ctx *c, uint64_t m) { (void)c, (void)m; probes++; }
static void scan(Ctx *c, uint64_t m, uint64_t now) { (void)c, (void)m, (void)now; scans++; }
/* (the game's takes: the present's apply, counted; a test that gives it an engine takes from that, as the real one does: coop_sync_take) */
static CoopSync *apply_engine;
static unsigned taken;
static CoopApply took[64];   /* (what was taken, in order, up to 64) */
static void apply(Ctx *c, uint64_t m) {
    (void)c, (void)m;
    applies++;
    CoopApply a[8];
    for (int n; apply_engine && (n = coop_sync_take(apply_engine, a, 8)) > 0;) {
        for (int i = 0; i < n && taken + (unsigned)i < sizeof took / sizeof *took; i++) took[taken + (unsigned)i] = a[i];
        taken += (unsigned)n;
    }
}
/* (host/oot_coop.c makes the story-scene list on a thread of its own; here it is whatever the test says: 1 ready, 0 still being made, -1 failed) */
static int scenes_answer = 1, scenes_asked;
static int scenes_ready(void) { scenes_asked++; return scenes_answer; }

#include OOT_COOP_PIECES

/* Link's update looking n times at the ocarina's wish: what the progress writer is asked with the mends' category and F_EQUIP_OCARINA, one look per update
   of Link, with Link's actor in the write's game; how many of the looks asked the game's equipment. */
static int looks(const ProgressWrite *w, int n) {
    ProgressWrite game = *w;
    const CoopApply ask = {.cat = COOP_CAT_N, .hash = F_EQUIP_OCARINA};
    int asked = 0;
    for (int i = 0; i < n; i++) asked += progress_write(&game, &ask);
    return asked;
}
static void put_text(uint64_t at, const char *text) { memcpy(GP(at), text, strlen(text) + 1); }
#ifdef OOT_HUD_DUE_MISSING   /* (a source before the HUD's refresh: nothing is ever owed, as it was; the checks that expect the refresh fail, the fixture still builds) */
static int hos_oot_coop_hud_due(Ctx *c) { (void)c; return 0; }
#endif

/* ---- the made-up database (the layout the source's header comment gives) */
static uint64_t mgr;
typedef struct { unsigned base, stride, cap, max; uint64_t entries, table; unsigned count; } Kind;
static Kind kinds[5];   /* Bool, Int, UInt, Enum, String64 */

static uint64_t entry_lookup(uint64_t m, unsigned base, unsigned stride, uint32_t hash) {
    const uint64_t k = m + base, table = ld(k + 0x18, 8), entries = ld(k + 0x10, 8);
    const uint32_t cap = (uint32_t)ld(k + 0x24, 4), count = (uint32_t)ld(k + 0x08, 4);
    for (uint32_t i = hash % cap, n = 0; cap && n < cap; n++, i = (i + 1) % cap) {
        const uint32_t h = (uint32_t)ld(table + 8ull * i, 4);
        if (h == hash) { const uint32_t idx = (uint32_t)ld(table + 8ull * i + 4, 4); return idx < count ? entries + (uint64_t)idx * stride : 0; }
        if (!h) return 0;
    }
    return 0;
}
static void kind_init(int t, unsigned base, unsigned stride, unsigned cap, unsigned max) {
    Kind *k = &kinds[t];
    k->base = base, k->stride = stride, k->cap = cap, k->max = max, k->count = 0;
    k->entries = galloc((uint64_t)stride * max), k->table = galloc(8ull * cap);
    st(mgr + base + 0x10, k->entries, 8), st(mgr + base + 0x18, k->table, 8), st(mgr + base + 0x24, cap, 4), st(mgr + base + 0x08, 0, 4);
    st(mgr + base + 0x28, 64, 4), st(mgr + base + 0x30, galloc(12 * 64), 8), st(mgr + base + 0x38, 0, 4);   /* the pending ring: 64 slots, none taken */
}
static void table_put(uint64_t table, unsigned cap, uint32_t hash, uint32_t idx) {
    uint32_t i = hash % cap;
    while (ld(table + 8ull * i, 4)) i = (i + 1) % cap;
    st(table + 8ull * i, hash, 4), st(table + 8ull * i + 4, idx, 4);
}
/* a flag: its entry's reset kinds, save file, default and current value */
static uint64_t add(int t, uint32_t hash, uint32_t reset, int32_t file, int32_t def, int32_t cur) {
    Kind *k = &kinds[t];
    const uint64_t e = k->entries + (uint64_t)k->count * k->stride;
    st(e, hash, 4), st(e + 0x08, reset, 4), st(e + 0x10, (uint32_t)file, 4);
    if (t == 0) st(e + 0x15, (uint64_t)def, 1), st(e + 0x16, (uint64_t)cur, 1);
    else st(e + 0x18, (uint32_t)def, 4), st(e + 0x1c, (uint32_t)cur, 4);
    table_put(k->table, k->cap, hash, k->count);
    st(mgr + k->base + 0x08, ++k->count, 4);
    return e;
}
/* a String64 flag: its entry's reset kinds, file and default "", the text pointer at +0x68 (a buffer of 64 bytes) holding text */
static uint64_t add_string(uint32_t hash, const char *text) {
    Kind *k = &kinds[4];
    const uint64_t e = k->entries + (uint64_t)k->count * k->stride, buf = galloc(64);
    st(e, hash, 4), st(e + 0x08, 8, 4), st(e + 0x10, 0, 4), st(e + 0x68, buf, 8), st(e + 0x70, 64, 4);
    memcpy(GP(buf), text, strlen(text) + 1);
    table_put(k->table, k->cap, hash, k->count);
    st(mgr + k->base + 0x08, ++k->count, 4);
    return e;
}
static uint64_t st_entries, st_table;
static unsigned st_count;
static void add_struct(uint32_t hash, const uint32_t (*m)[2], unsigned n) {
    const unsigned cap = 16;
    const uint64_t e = st_entries + (uint64_t)st_count * 0x20, t = galloc(8ull * cap);
    for (unsigned i = 0; i < n; i++) table_put(t, cap, m[i][0], m[i][1]);
    st(e + 0x08, t, 8), st(e + 0x14, cap, 4);
    table_put(st_table, 64, hash, st_count);
    st(mgr + 0xc10, ++st_count, 4);
}

enum { NB = 40 };
static uint32_t plain[NB];

static void make_database(void) {
    heap_at = 0x10000000ull;
    memset(regions[1].mem, 0, regions[1].size);
    mgr = galloc(0xd80);
    const uint64_t holder = galloc(8);
    st(holder, mgr, 8), st(0x84c9e180ull, holder, 8);
    kind_init(0, 0x008, 0x18, 128, 100), kind_init(1, 0x0c8, 0x28, 64, 60), kind_init(2, 0x788, 0x28, 8, 4);
    kind_init(3, 0x248, 0x38, 16, 8);
    kind_init(4, 0x608, 0x108, 16, 8);
    st(mgr + 0x608 + 0x30, galloc(0x58 * 64), 8);   /* the String64 ring's slots are 0x58 bytes */
    st_entries = galloc(0x20 * 16), st_table = galloc(8 * 64), st_count = 0;
    st(mgr + 0xc18, st_entries, 8), st(mgr + 0xc20, st_table, 8), st(mgr + 0xc2c, 64, 4), st(mgr + 0xc10, 0, 4);
    for (int i = 0; i < NB; i++) plain[i] = 0x10000001u + 0x1000u * (uint32_t)i, add(0, plain[i], 8, 0, 0, i & 1);
}

/* hashes of the made-up flags (the real ones the source names where it names them) */
enum {
    B_TEMP = 0x20000001, B_DAY = 0x20000002, B_OPTION = 0x20000003, B_FILE1 = 0x20000004, B_NOFILE = 0x20000005,
    B_NORESET = 0x20000006, B_INV = 0x20000007, B_FIRSTGET = 0x20000008, B_COLLIDE = 0x20000008 + 128,
    I_POUCH = 0x30000001, I_OTHER = 0x30000002, I_KEYS = 0x30000003, I_DUNGEON_OTHER = 0x30000004, I_WALLET = 0x30000005,
    I_CAP_SEEDS = 0x30000006, I_CAP_OTHER = 0x30000007, I_UNRELATED = 0x30000008, P_ITEM = 0x40000001, P_QUEST = 0x40000002,
    P_OWN = 0x40000003, P_AMMO0 = 0x40000004, P_AMMO1 = 0x40000005, D_FOREST = 0x40000006, P_LENS = 0x40000007,
    /* the Lens of Truth's count: an ordinary item the game never takes back, so shared, not one of the per-player
       counts beside the masks' (there a Lens one player got would never reach the others) */
    I_LENS = 0x49d1c374,
};

static GFlag *must(uint32_t hash) {
    GFlag *f = flag_by_hash(hash);
    if (!f) fprintf(stderr, "FAIL: flag %08x is not in the table\n", hash), failures++;
    return f;
}

/* ---- what one player's game owns is not what the group has done: flags a game sets and clears again stay out of the room.
   Saved Bools like the rest (reset 8, file 0, default 0 in the game's own list), so classify would share every one of them and
   only a list tells them apart: where one player stands, what he is fighting, a record of his failed try, a refill that came back
   for him. Shared, another player's "Link stands here" lands in this game (another co-op's report 108: one player's song event took
   the other Link's side of the Song of Time block). */

/* MurmurHash3 x86 32-bit, seed 0: how the game names its flags. This test's own copy, so that every name below must give the hash
   the source lists, and "Sequence_IsChildhood" the one it already has for Link's age. */
static uint32_t murmur3(const char *s) {
    const uint32_t c1 = 0xcc9e2d51u, c2 = 0x1b873593u;
    const size_t n = strlen(s), rest = n & 3;
    const uint8_t *b = (const uint8_t *)s;
    uint32_t h = 0, k;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        k = (uint32_t)b[i] | (uint32_t)b[i + 1] << 8 | (uint32_t)b[i + 2] << 16 | (uint32_t)b[i + 3] << 24;
        k *= c1, k = k << 15 | k >> 17, k *= c2;
        h ^= k, h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
    }
    if (rest) {
        k = 0;
        if (rest == 3) k ^= (uint32_t)b[i + 2] << 16;
        if (rest >= 2) k ^= (uint32_t)b[i + 1] << 8;
        k ^= (uint32_t)b[i];
        k *= c1, k = k << 15 | k >> 17, k *= c2;
        h ^= k;
    }
    h ^= (uint32_t)n, h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

/* what the table left out before these lists: the six flags of where one player stands in a boss fight, and Link's age (a saved Bool
   that STARTS true (reset 8, file 0), so an adult is "changed from its default": shared, it made every child player adult at the
   accept (B's log of reports/BandwidthUx-files/sessions/bw-after-burst-apart: "applied progress cea220d3 = 0", the map still
   KokiriForest_Child)) */
static const uint32_t boss_area[] = {0xe44433dc, 0x88b1b922, 0xf0adbc2e, 0x3822d87a, 0x8046b089, 0x0d94327f};
static const uint32_t own_state[] = {0xcea220d3};

/* the groups, each with the names the game uses (nothing of the game's data: a name is a string, and the hash is the game's own):
   PG_PLACE: 28 flags a room graph's area or sensor nodes set true and false as Link comes and goes ("Link is left of the Song of Time
   block", "Link is in the falling-ceiling room", the Spirit Temple's PlayerPosChange, the Fire Temple's IsAtCorrectArea, ...), read
   by that player's own event and by no room graph;
   PG_SIDE: 7 more of the kind, found by the words the other co-op leaves out as "one player alone" (IsPlayerIn, InBattle, DoorSide,
   RightSide, InTheWater): the Water Temple's Dark Link room (where Link stands, the fight is on, which side of the door), its room 02's
   side, the Ice Cavern's room 07 side, the Well's water source;
   PG_TRY: 5 records a room graph sets when one player's try failed or reset (the Deku Tree's room K, three Fire Temple switches, a
   Ganon's Castle candle), read by no graph;
   PG_ROOM: 15 saved Bools of a room graph's unnamed gimmicks (members of the game's struct "AutogenGameDataLogicNode": the game's list
   keeps the hash and the name of the struct, no name of its own) that are one player's own: a pot or grass that comes back for the player
   who has no bombs, arrows or sticks, a gossip stone's fairy, a walked-in record;
   PG_BOTH: 5 saved Bools (start false, reset 8, file 0) that the game's own logic sets AND clears again: Malon's appearance in the market and
   at the castle, the Kokiri guards of the forest and the Lost Woods, the forest exit's Kokiri (the other co-op's story list keeps exactly
   these out): a 1 raised in one game stays in the room, and a game that cleared it itself gets it back at its next load;
   PG_FAIRY: 8 saved Bools (start false, reset 8, file 0) of the Great Fairy fountains' visits: the first meeting, the one named for no magic
   at Din's Fire demo, the five meetings and the completion message (the other co-op's issue 244 keeps these with each game: a visit's
   record is the record of the player who made the visit, and a shared one could make a game skip a meeting its player never saw). The four
   other flags of that issue's twelve are not here: the game's own reset kind (or an Int) already keeps them out of the room. */
enum { PG_PLACE, PG_SIDE, PG_TRY, PG_ROOM, PG_BOTH, PG_FAIRY, PG_GROUPS };
typedef struct { int group; const char *name; uint32_t hash; } PerGame;
static const PerGame per_game[] = {
    {PG_PLACE, "ForestTemple_IsInFallingCeilingRoom", 0xece4e747},
    {PG_PLACE, "ForestTemple_IsLeftOfTimeBLock", 0xaa70c440},
    {PG_PLACE, "BottomOfTheWell_Level_Room_01_InTheCenterArea", 0x4777f331},
    {PG_PLACE, "BottomOfTheWell_Level_Room_01_InTheDivingArea", 0xc6a4aa65},
    {PG_PLACE, "BottomOfTheWell_Level_Room_01_InTheReturnArea", 0x99da5f45},
    {PG_PLACE, "BottomOfTheWell_Level_Room_09_NearRock", 0x5601772d},
    {PG_PLACE, "DodongoCavern_Room10_PlayerOutOfRoom", 0x7d1f6539},
    {PG_PLACE, "FireTemple_Room04_IsAtCorrectArea", 0x6aaaf7d2},
    {PG_PLACE, "FireTemple_Room12_IsAtCorrectArea", 0xbfe66553},
    {PG_PLACE, "ForestTemple_Room08_ClimbIvy_Near", 0x7c5d6ee1},
    {PG_PLACE, "GerudoTrainingGround_Dungeon_Room03_InSecretRoom", 0xef8de0e5},
    {PG_PLACE, "GerudoTrainingGround_Dungeon_Room08_InSecretRoom", 0xfe3d998c},
    {PG_PLACE, "IceCavern_Room01Demo_Far", 0x111201d5},
    {PG_PLACE, "InsideJabuJabuBelly_Room09_TBoxNearRuto", 0xf99477ee},
    {PG_PLACE, "InsideJabuJabuBelly_Room12_TBoxNearRuto", 0xc3cf4176},
    {PG_PLACE, "InsideJabuJabuBelly_Room14_IsNearGimmick", 0xd0440e02},
    {PG_PLACE, "InsideJabuJabuBelly_Room14_PlayerIsUnder", 0xafd95a4a},
    {PG_PLACE, "InsideJabuJabuBelly_Room18_IsInHiddenArea", 0x3d1102e5},
    {PG_PLACE, "InsideTheDekuTree_RoomA_NearScaffold", 0xe27b79a0},
    {PG_PLACE, "ShadowTemple_Level_Room_09_Away", 0x645bf023},
    {PG_PLACE, "ShadowTemple_Level_Room_13_PlayerPosCheck", 0x89758470},
    {PG_PLACE, "SpiritTemple_LevelRoom_02_PlayerPosChange1_2", 0x9121e5ba},
    {PG_PLACE, "SpiritTemple_LevelRoom_02_PlayerPosChange2", 0x58b66e09},
    {PG_PLACE, "SpiritTemple_LevelRoom_02_PlayerPosChange2_2", 0x1632014b},
    {PG_PLACE, "SpiritTemple_Level_Room_02_PlayerPosChange1", 0x2ea866dc},
    {PG_PLACE, "SpiritTemple_Room16_PlayerPosCheck", 0x833295b6},
    {PG_PLACE, "WaterTemple_Room00_Switch_NearThePlatform", 0xc0f55710},
    {PG_PLACE, "WaterTemple_Room00_Switch_NearTheShutter", 0x2f3bb3de},
    {PG_SIDE, "WaterTemple_IsPlayerInDarkLinkRoom", 0x3b9398e7},
    {PG_SIDE, "WaterTemple_DarkLink_InBattle", 0x127c57f8},
    {PG_SIDE, "WaterTemple_DarkLinkRoom_DoorSide", 0x670a179c},
    {PG_SIDE, "WaterTemple_DarkLinkRoom_RightSide", 0x3ff7a89a},
    {PG_SIDE, "WaterTemple_Room02_IsRightSide", 0xe1006e4c},
    {PG_SIDE, "IceCavern_Room07_RightSide", 0xa0c0e173},
    {PG_SIDE, "BottomOfTheWell_Level_Room_01_InTheWaterSource", 0x15c45ec4},
    {PG_TRY, "InsideTheDekuTree_RoomK_Failure", 0xf0368aad},
    {PG_TRY, "FireTemple_Room08_SwitchWasReset", 0x55e67eba},
    {PG_TRY, "FireTemple_Room10_SwitchWasReset", 0x92ac81e8},
    {PG_TRY, "FireTemple_Room13_SwitchWasReset", 0x0e86f3db},
    {PG_TRY, "InsideGanonCastle_Dungeon_Room08_CandleWasReset", 0xe5ba1fc5},
    {PG_ROOM, NULL, 0x85dc97ff},   /* BottomOfTheWell: a refill respawn */
    {PG_ROOM, NULL, 0x9c7297e5},   /* BottomOfTheWell: a refill respawn */
    {PG_ROOM, NULL, 0xbf6652d9},   /* BottomOfTheWell: a refill respawn */
    {PG_ROOM, NULL, 0xaecf3cfe},   /* DodongoCavern: a gossip stone's fairy */
    {PG_ROOM, NULL, 0xbd902a5b},   /* ForestTemple: a refill respawn */
    {PG_ROOM, NULL, 0x58445aa7},   /* GerudoTrainingGround: a refill respawn */
    {PG_ROOM, NULL, 0xcfcfd932},   /* GerudoTrainingGround: a refill respawn */
    {PG_ROOM, NULL, 0x9de51737},   /* InsideGanonCastle: one player walked into an area */
    {PG_ROOM, NULL, 0x21958973},   /* InsideTheDekuTree: a refill respawn */
    {PG_ROOM, NULL, 0xfe6d1779},   /* InsideTheDekuTree: a refill respawn */
    {PG_ROOM, NULL, 0x0fa9d971},   /* ShadowTemple: a refill respawn */
    {PG_ROOM, NULL, 0x20062808},   /* ShadowTemple: a refill respawn */
    {PG_ROOM, NULL, 0x47c1b028},   /* ShadowTemple: a refill respawn */
    {PG_ROOM, NULL, 0x695215f6},   /* ShadowTemple: a refill respawn */
    {PG_ROOM, NULL, 0x186adf43},   /* SpiritTemple: a refill respawn */
    {PG_BOTH, "IsMalonAppear_Market", 0x291f87b2},
    {PG_BOTH, "IsMalonAppear_HyruleCastleSecondTime", 0xfd1b310e},
    {PG_BOTH, "KokiriForest_Npc_Kokiri_Blocker", 0xc6724c2e},
    {PG_BOTH, "LostWood_Npc_Kokiri_Blocker", 0xa1eb22e6},
    {PG_BOTH, "KokiriForest_Npc_Kokiri_007_Child_Blocker", 0xf0fde374},
    {PG_FAIRY, "GreatFairy_MeetFirst", 0x508b472d},
    {PG_FAIRY, "GreatFairy_HasNoMPOnDinDemo", 0xccb86260},
    {PG_FAIRY, "Meet_GreatFairy_01", 0x9cfe9836},
    {PG_FAIRY, "Meet_GreatFairy_02", 0xf8106300},
    {PG_FAIRY, "Meet_GreatFairy_03", 0x3ff29ed3},
    {PG_FAIRY, "Meet_GreatFairy_04", 0x732acbf1},
    {PG_FAIRY, "Meet_GreatFairy_05", 0xbe878637},
    {PG_FAIRY, "Meet_GreatFairy_CompleteMessage", 0x2fe03182},
};
#define PER_GAME_N (sizeof per_game / sizeof per_game[0])

#define CHECK_FLAG(x, f) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (%s %08x)\n", __LINE__, #x, (f)->name ? (f)->name : "a room Bool, no name", (f)->hash); failures++; } } while (0)

/* a hash that is not one of the lists' (checked below), the control of a listed one: the same entry, shared */
static uint32_t control_of(uint32_t hash) { return hash ^ 0x00408000u; }
/* and one for the struct path */
static uint32_t member_of(uint32_t hash) { return hash ^ 0x00020400u; }

/* The schema as the source forms it (host/oot_coop.c build_table): FNV-1a over the domain, the build and every flag of the table in the
   order of its hash (hash, category, type, limit). This copy is checked against the real one on the table below, and then asked what
   the table that shared the listed flags would have had. */
typedef struct { uint32_t hash; int cat; } Row;
static int cmp_row(const void *a, const void *b) {
    const uint32_t x = ((const Row *)a)->hash, y = ((const Row *)b)->hash;
    return x < y ? -1 : x > y;
}
static uint32_t schema_of(Row *rows, size_t n) {
    qsort(rows, n, sizeof *rows, cmp_row);
    uint64_t sh = 0xcbf29ce484222325ull;
    for (const char *p = "longshot-coop-sync/1 "; *p; p++) sh = (sh ^ (uint8_t)*p) * 0x100000001b3ull;
    for (const char *p = hos_main_build_id; *p; p++) sh = (sh ^ (uint8_t)*p) * 0x100000001b3ull;
    for (size_t i = 0; i < n; i++) {
        const uint64_t row[2] = {rows[i].hash | (uint64_t)rows[i].cat << 32, 1};
        for (int b = 0; b < 16; b++) sh = (sh ^ (uint8_t)(row[b / 8] >> 8 * (b % 8))) * 0x100000001b3ull;
    }
    const uint32_t schema = (uint32_t)(sh ^ sh >> 32);
    return schema ? schema : 1;
}

static void check_per_game_flags(Ctx *c) {
    const int failed_before = failures;
    int counts[PG_GROUPS] = {0};
    CHECK(murmur3("Sequence_IsChildhood") == 0xcea220d3u);

    /* the lists: each hash is the game's hash of its name, is in the source's list, and is there once; the source's list holds these,
       the boss six and the age and nothing else (a flag that is not here and should stay shared must not be unshared by accident) */
    for (size_t i = 0; i < PER_GAME_N; i++) {
        const PerGame *f = &per_game[i];
        counts[f->group]++;
        if (f->name) CHECK_FLAG(murmur3(f->name) == f->hash, f);
        CHECK_FLAG(COOP_FLAG_IN(unshared_flags, f->hash), f);
        for (size_t j = 0; j < i; j++) CHECK_FLAG(per_game[j].hash != f->hash, f);
        CHECK_FLAG(!COOP_FLAG_IN(boss_area, f->hash) && !COOP_FLAG_IN(own_state, f->hash), f);
        CHECK_FLAG(!COOP_FLAG_IN(unshared_flags, control_of(f->hash)) && !COOP_FLAG_IN(unshared_flags, member_of(f->hash)), f);
        for (size_t j = 0; j < PER_GAME_N; j++) CHECK_FLAG(per_game[j].hash != control_of(f->hash) && per_game[j].hash != member_of(f->hash), f);
    }
    CHECK(counts[PG_PLACE] == 28 && counts[PG_SIDE] == 7 && counts[PG_TRY] == 5 && counts[PG_ROOM] == 15 && counts[PG_BOTH] == 5 && counts[PG_FAIRY] == 8);
    const size_t nlist = sizeof unshared_flags / sizeof *unshared_flags;
    CHECK(nlist == sizeof boss_area / sizeof *boss_area + sizeof own_state / sizeof *own_state + PER_GAME_N);
    for (size_t i = 0; i < nlist; i++) {
        int known = COOP_FLAG_IN(boss_area, unshared_flags[i]) || COOP_FLAG_IN(own_state, unshared_flags[i]);
        for (size_t j = 0; j < PER_GAME_N; j++) known |= per_game[j].hash == unshared_flags[i];
        for (size_t j = 0; j < i; j++) CHECK(unshared_flags[j] != unshared_flags[i]);
        if (!known) fprintf(stderr, "FAIL: unshared_flags holds %08x, which no group names\n", unshared_flags[i]), failures++;
    }

    /* classify: an entry shaped like the real ones (a saved Bool, reset by a new game, a load or both, file 0, default 0) is left out;
       the same entry with a hash that is not listed is progress (so only the list keeps it out) */
    Sets none;
    memset(&none, 0, sizeof none);
    static const uint32_t resets[] = {8, 16, 32};
    for (size_t i = 0; i < PER_GAME_N; i++) {
        const PerGame *f = &per_game[i];
        for (size_t r = 0; r < sizeof resets / sizeof *resets; r++) {
            CHECK_FLAG(classify(0, f->hash, resets[r], 0, 0, &none).cat < 0, f);
            const Class k = classify(0, control_of(f->hash), resets[r], 0, 0, &none);
            CHECK_FLAG(k.cat == COOP_CAT_PROGRESS && k.max == 1 && !k.inv, f);
        }
    }

    /* the table: the listed flags set, as while a player stands there, with their controls; four listed ones (one of each group) and
       four more controls are also members of the "got it once" struct, which classify reads: a list hash that is in a shared struct is
       not shared by that path either (the room Bools are members of another struct, AutogenGameDataLogicNode, that it never reads) */
    make_database();
    kind_init(0, 0x008, 0x18, 512, 400);   /* a Bool table that holds all of these (the made-up one holds 100) */
    uint32_t first_get[2 * PG_GROUPS][2];
    Row rows[2 * PER_GAME_N + 8];
    size_t nrows = 0;
    for (size_t i = 0; i < PER_GAME_N; i++) {
        add(0, per_game[i].hash, 8, 0, 0, 1);
        add(0, control_of(per_game[i].hash), 8, 0, 0, 1);
        rows[nrows++] = (Row){control_of(per_game[i].hash), COOP_CAT_PROGRESS};
    }
    for (int g = 0; g < PG_GROUPS; g++) {
        size_t first = 0;
        while (per_game[first].group != g) first++;
        const uint32_t listed = per_game[first].hash, member = member_of(listed);
        add(0, member, 8, 0, 0, 1);
        rows[nrows++] = (Row){member, COOP_CAT_ITEMS};
        first_get[2 * g][0] = 0x5101 + 2u * (uint32_t)g, first_get[2 * g][1] = listed;
        first_get[2 * g + 1][0] = 0x5102 + 2u * (uint32_t)g, first_get[2 * g + 1][1] = member;
    }
    add_struct(S_FIRST_GET, (const uint32_t (*)[2])first_get, 2 * PG_GROUPS);
    for (size_t i = 0; i < sizeof boss_area / sizeof *boss_area; i++) add(0, boss_area[i], 8, 0, 0, 1);
    for (size_t i = 0; i < sizeof own_state / sizeof *own_state; i++) add(0, own_state[i], 8, 0, 1, 0);
    CHECK(build_table(c, mgr) == 1);
    CHECK(G.nflags == (int)(PER_GAME_N + PG_GROUPS) && G.count[COOP_CAT_PROGRESS] == (unsigned)PER_GAME_N &&
          G.count[COOP_CAT_ITEMS] == (unsigned)PG_GROUPS);
    for (size_t i = 0; i < PER_GAME_N; i++) {
        const PerGame *f = &per_game[i];
        CHECK_FLAG(!flag_by_hash(f->hash) && limit_fn(COOP_CAT_PROGRESS, f->hash, NULL) == 0, f);   /* not in the table: the engine would refuse it too */
        GFlag *g = must(control_of(f->hash));
        if (g) CHECK_FLAG(g->cat == COOP_CAT_PROGRESS && raw_of(c, g) == 1 && reg_of(g, 1) == 1 && limit_fn(COOP_CAT_PROGRESS, g->hash, NULL) == 1, f);
    }
    for (int g = 0; g < PG_GROUPS; g++) {
        GFlag *m = must(first_get[2 * g + 1][1]);
        if (m) CHECK(m->cat == COOP_CAT_ITEMS);   /* the struct path is live: a member that is not listed is shared */
        CHECK(!flag_by_hash(first_get[2 * g][1]));
    }
    for (size_t i = 0; i < sizeof boss_area / sizeof *boss_area; i++) CHECK(!flag_by_hash(boss_area[i]));
    CHECK(!flag_by_hash(own_state[0]));

    /* the schema: this table's is the one the source forms; the table that shared the listed flags too (the one before: a listed
       flag that is a member of the "got it once" struct was an item there, the others progress) has another, so has the table with
       any one of them back: games of this head and of the one before refuse each other's progress */
    const uint32_t schema = G.schema;
    CHECK(schema != 0 && schema_of(rows, nrows) == schema);
    int before_cat[PER_GAME_N];
    for (size_t i = 0; i < PER_GAME_N; i++) {
        before_cat[i] = COOP_CAT_PROGRESS;
        for (int g = 0; g < PG_GROUPS; g++)
            if (first_get[2 * g][1] == per_game[i].hash) before_cat[i] = COOP_CAT_ITEMS;
    }
    Row old[sizeof rows / sizeof *rows];
    memcpy(old, rows, nrows * sizeof *rows);
    for (size_t i = 0; i < PER_GAME_N; i++) old[nrows + i] = (Row){per_game[i].hash, before_cat[i]};
    CHECK(schema_of(old, nrows + PER_GAME_N) != schema);
    for (size_t i = 0; i < PER_GAME_N; i++) {
        memcpy(old, rows, nrows * sizeof *rows);
        old[nrows] = (Row){per_game[i].hash, before_cat[i]};
        CHECK_FLAG(schema_of(old, nrows + 1) != schema, &per_game[i]);
    }
    if (failures == failed_before)
        printf("PASS: %u flags of what one player's game owns (places, sides, failed tries, room Bools, flags the game sets and clears itself, a Great Fairy fountain's visits) are not shared, their controls are, and the schema moves\n", (unsigned)PER_GAME_N);
}

static int discard_message(int member, uint8_t kind, const uint8_t *bytes, size_t size, void *user) {
    (void)member, (void)kind, (void)bytes, (void)size, (void)user;
    return 1;
}

typedef struct { CoopSync *receiver; int sender; } ConsentLink;
static int consent_send(int member, uint8_t kind, const uint8_t *bytes, size_t n, void *user) {
    ConsentLink *link = user;
    (void)member;
    coop_sync_receive(link->receiver, link->sender, kind, bytes, n, now_ms);
    return 1;
}

static void check_consent_publication(void) {
    CoopSync *one = coop_sync_new(1, 77), *two = coop_sync_new(2, 77);
    uint8_t seed[32] = {1};
    coop_sync_seed(one, seed);
    seed[0] = 2, coop_sync_seed(two, seed);
    coop_sync_name(one, "One"), coop_sync_name(two, "Two");
    const int ids[] = {1, 2};
    const uint64_t sessions[] = {101, 202};
    CoopRules rules;
    coop_rules_default(&rules);
    coop_sync_settings(one, &rules, 1), coop_sync_settings(two, &rules, 0);
    coop_sync_room(one, "CONSENT", 1, ids, sessions, 2, 1, now_ms);
    coop_sync_room(two, "CONSENT", 2, ids, sessions, 2, 1, now_ms);
    ConsentLink to_one = {one, 2}, to_two = {two, 1};
    for (int i = 0; i < 60; i++) {
        now_ms += 100;
        coop_sync_tick(one, now_ms, consent_send, &to_two);
        coop_sync_tick(two, now_ms, consent_send, &to_one);
    }
    G.eng = one;
    current_view = (CoopView){.state = COOP_JOINED, .version = 7, .self = 1, .session = 101, .n = 2,
                             .member = {{.id = 1, .session = 101}, {.id = 2, .session = 202}}};
    G.view = current_view;
    publish_members();
    CHECK(accepted_members == 0);   /* in the roster and identified, not accepted */
    CHECK(!presented_members && !chat_accepted && !chat_members && !hits_share);
    CoopOffer offer;
    CHECK(coop_sync_offer(one, &offer, now_ms) && coop_sync_accept(one, offer.token));
    publish_members();
    CHECK(accepted_members == (1u << 2) && accepted_view.version == 7 && accepted_view.member[1].session == 202);
    CHECK(!presented_members && !chat_accepted && !chat_members && !hits_share); /* identity consent alone has no presentation */
    coop_sync_copied(one, 1);
    publish_members();
    CHECK(presented_members == (1u << 2) && hits_share);
    CHECK(chat_accepted && chat_members == presented_members && chat_epoch == offer.rules.epoch);
    current_view.member[1].session = 303;
    publish_members();
    CHECK(!accepted_members);       /* publication reads the live view, not the cached G.view */
    CHECK(!presented_members && !chat_members);
    current_view.member[1].session = 202;
    CHECK(coop_sync_remove(one, 2));
    publish_members();
    CHECK(!accepted_members);       /* removed, still in the roster */
    CHECK(!presented_members && !chat_members);
    current_view.state = COOP_LEFT;
    publish_members();
    CHECK(!accepted_members);
    CHECK(!presented_members && !chat_accepted && !chat_members && !hits_share);
    accepted_members = 1u << 2;
    publish_none();
    CHECK(!accepted_members && !accepted_view.session);
    CHECK(!presented_members && !chat_accepted && !chat_members && !chat_epoch && !chat_safe);
    G.eng = NULL;
    coop_sync_free(one), coop_sync_free(two);
}

/* ---- friends kept: three real engines meet and the host publishes A's consent (the user's decision of 15 November): a
   member that joins, is silent about who it is, identifies, is accepted, or one that leaves, moves nobody else's body,
   label or chat, in the frames between the session's publication and the consent callback too; the rules still take
   everyone. B's body ticket is the witness: it works only while nothing about B or the room's terms changed. */
typedef struct { CoopSync *e[4]; int present[4]; unsigned silent; } Mesh;
typedef struct { Mesh *m; int from; } MeshLink;
static int mesh_send(int member, uint8_t kind, const uint8_t *bytes, size_t n, void *user) {
    MeshLink *l = user;
    for (int to = 1; to <= 3; to++) {
        if (to == l->from || !l->m->present[to] || (member && member != to) || (l->m->silent >> l->from & 1)) continue;
        coop_sync_receive(l->m->e[to], l->from, kind, bytes, n, now_ms);
    }
    return 1;
}
static void mesh_run(Mesh *m, unsigned ms) {
    for (unsigned t = 0; t < ms; t += 50) {
        now_ms += 50;
        for (int id = 1; id <= 3; id++) {
            MeshLink l = {m, id};
            if (m->present[id]) coop_sync_tick(m->e[id], now_ms, mesh_send, &l);
        }
    }
}
static const uint64_t mesh_session[4] = {0, 101, 202, 303};
static void mesh_roster(Mesh *m) {
    int ids[3], n = 0;
    uint64_t sessions[3];
    for (int id = 1; id <= 3; id++)
        if (m->present[id]) ids[n] = id, sessions[n++] = mesh_session[id];
    for (int id = 1; id <= 3; id++)
        if (m->present[id]) coop_sync_room(m->e[id], "KEEPS1", id, ids, sessions, n, 1, now_ms);
}
/* the live view of A (the session's): who is present now, one version later */
static void mesh_live(const Mesh *m) {
    current_view.state = COOP_JOINED, current_view.self = 1, current_view.session = 101, current_view.n = 0, current_view.version++;
    for (int id = 1; id <= 3; id++)
        if (m->present[id]) current_view.member[current_view.n++] = (CoopPeer){.id = id, .session = mesh_session[id]};
}
static int body_ok(void *game, const void *payload) { (void)game; (void)payload; return 1; }
static int ticket_works(const CoopGameplayTicket *t) { int pose = 0; return coop_gameplay_dispatch(&G.gameplay, t, &pose, sizeof pose, NULL); }

static void check_consent_keep_publication(void) {
    Mesh m = {0};
    uint8_t seed[32] = {0};
    CoopRules rules;
    coop_rules_default(&rules);
    CHECK(coop_feature_set(&rules, COOP_RULE_PRESENCE, COOP_PRESENCE_SUPPORTED));
    for (int id = 1; id <= 3; id++) {
        m.e[id] = coop_sync_new((uint64_t)id, 77);
        seed[0] = (uint8_t)id, coop_sync_seed(m.e[id], seed);
        char name[8];
        snprintf(name, sizeof name, "P%d", id);
        coop_sync_name(m.e[id], name);
        coop_sync_settings(m.e[id], &rules, id == 1);
    }
    m.present[1] = m.present[2] = 1;
    mesh_roster(&m);
    mesh_run(&m, 4000);
    G.eng = m.e[1];
    G.gameplay = (CoopGameplay){0};
    G.bound = G.gate = G.loaded = 1, G.save_generation = G.area_generation = 1, G.presence = 0;
    const CoopGameplayWriter bodies = {COOP_GAMEPLAY_VERSION, sizeof bodies, COOP_GAMEPLAY_BODIES, COOP_GAMEPLAY_PRESENTATION, sizeof(int), body_ok};
    CHECK(coop_gameplay_register(&G.gameplay, &bodies));
    memset(&current_view, 0, sizeof current_view);
    mesh_live(&m);
    G.view = current_view;
    CoopOffer o;
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && coop_sync_accept(m.e[1], o.token));
    coop_sync_copied(m.e[1], 1);
    publish_members();
    gameplay_context_locked();
    CoopGameplayTicket tb, tc;
    CHECK(presented_members == 1u << 2 && chat_enabled && chat_members == 1u << 2 && hits_share && G.presence == COOP_PRESENCE_SUPPORTED);
    CHECK(coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_BODIES, 2, 202, &tb) && ticket_works(&tb));

    /* C appears: in the frames before the engine hears of it, then in the engine, silent about who it is */
    m.present[3] = 1, m.silent = 1u << 3;
    mesh_live(&m);
    gameplay_context_locked();   /* (the game thread's frame between the session's publication and the callback) */
    CHECK(G.presence && ticket_works(&tb) && !G.gameplay.context.accepted_session[3]);
    mesh_roster(&m);
    G.view = current_view;
    publish_members();
    CHECK(presented_members == 1u << 2 && chat_enabled && chat_members == 1u << 2 && accepted_members == 1u << 2 && hits_share);
    CHECK(ticket_works(&tb) && G.presence);   /* publish_members can only narrow: it has not taken B's ticket */
    mesh_run(&m, 2000);
    publish_members();
    gameplay_context_locked();
    CHECK(presented_members == 1u << 2 && chat_enabled && ticket_works(&tb) && G.presence);
    mesh_run(&m, 9000);
    publish_members();
    gameplay_context_locked();
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && o.unidentified == 1 && !o.accepted);
    CHECK(presented_members == 1u << 2 && chat_enabled && chat_members == 1u << 2 && ticket_works(&tb) && G.presence &&
          !G.gameplay.context.accepted_session[3] && !(G.gameplay.context.capabilities & COOP_GAMEPLAY_DURABLE));

    /* C says who it is: pending until A accepts it */
    m.silent = 0;
    mesh_run(&m, 4000);
    publish_members();
    gameplay_context_locked();
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && !o.unidentified && !o.accepted);
    CHECK(presented_members == 1u << 2 && chat_enabled && chat_members == 1u << 2 && accepted_members == 1u << 2 && ticket_works(&tb));

    /* A accepts it: C is shown and talks; B's ticket is not touched, nor by the maker admitting C to the pools */
    CHECK(coop_sync_accept(m.e[1], o.token));
    const uint32_t epoch = o.rules.epoch;
    publish_members();
    gameplay_context_locked();
    CHECK(presented_members == (1u << 2 | 1u << 3) && chat_members == (1u << 2 | 1u << 3) && chat_enabled && ticket_works(&tb));
    CHECK(G.gameplay.context.accepted_session[3] == 303 && coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_BODIES, 3, 303, &tc) && ticket_works(&tc));
    mesh_run(&m, 3000);
    publish_members();
    gameplay_context_locked();
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && o.rules.epoch > epoch && o.accepted);
    CHECK(presented_members == (1u << 2 | 1u << 3) && ticket_works(&tb) && ticket_works(&tc));

    /* B leaves: A and C keep each other; in the frame before the engine hears of it nothing is lost either. The session thread's
       publication (the live roster no longer lists B) can only narrow, and narrows B's binding alone: it must not close the
       context for C, so it runs here BEFORE the game thread's frame has rebuilt the context from the same roster */
    m.present[2] = 0;
    mesh_live(&m);
    CHECK(G.gameplay.context.accepted_session[2] == 202 && G.gameplay.context.accepted_session[3] == 303 && ticket_works(&tc));
    publish_members();
    CHECK(G.gameplay.context.capabilities && G.presence && ticket_works(&tc) && !ticket_works(&tb));
    CHECK(!G.gameplay.context.accepted_session[2] && G.gameplay.context.accepted_session[3] == 303 && G.gameplay.context.terms);
    gameplay_context_locked();
    CHECK(G.presence && !ticket_works(&tb) && ticket_works(&tc) && !G.gameplay.context.accepted_session[2] && G.gameplay.context.accepted_session[3] == 303);
    mesh_roster(&m);
    G.view = current_view;
    publish_members();
    CHECK(presented_members == 1u << 3 && chat_members == 1u << 3 && chat_enabled && ticket_works(&tc) && G.presence);
    gameplay_context_locked();
    CHECK(ticket_works(&tc) && G.presence);

    /* the maker's rules change: everyone is withdrawn, at once */
    CHECK(coop_feature_set(&rules, COOP_RULE_PRESENCE, COOP_PRESENCE_SUPPORTED & ~COOP_PRESENCE_HEALTH));
    coop_sync_settings(m.e[1], &rules, 1);
    mesh_run(&m, 3000);
    publish_members();
    CHECK(!presented_members && !chat_enabled && !chat_members && !hits_share && !ticket_works(&tc));
    gameplay_context_locked();
    CHECK(!G.presence && !ticket_works(&tc));

    G.eng = NULL;
    for (int id = 1; id <= 3; id++) coop_sync_free(m.e[id]);
    if (!failures) puts("PASS: three real engines: a newcomer (silent, identified, accepted) and a leave move nobody else's body, chat or ticket; the rules take everyone");
}

static uint32_t any_limit(int cat, uint32_t hash, void *user) { (void)cat, (void)hash, (void)user; return 1; }

/* Two real engines in one room, both players accepted it and both saves are copied; the second one set a progress flag the first
   does not have, so the room owes the first one a value. */
static void pair_up(CoopSync **out_one, CoopSync **out_two) {
    CoopSync *e[2] = {coop_sync_new(1, 77), coop_sync_new(2, 77)};
    static const uint8_t index_key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t seed[32] = {1};
    const int ids[] = {1, 2};
    const uint64_t sessions[] = {101, 202};
    CoopRules rules;
    coop_rules_default(&rules);
    for (int i = 0; i < 2; i++) {
        seed[0] = (uint8_t)(i + 1);
        coop_sync_index_key(e[i], index_key), coop_sync_seed(e[i], seed), coop_sync_limits(e[i], any_limit, NULL);
        coop_sync_name(e[i], i ? "Two" : "One");
        coop_sync_rebind(e[i]);
        coop_sync_settings(e[i], &rules, i == 0);
        coop_sync_room(e[i], "HOLDEV", i + 1, ids, sessions, 2, 1, now_ms);
    }
    ConsentLink to_one = {e[0], 2}, to_two = {e[1], 1};
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 80; i++) {
            now_ms += 100;
            coop_sync_tick(e[0], now_ms, consent_send, &to_two);
            coop_sync_tick(e[1], now_ms, consent_send, &to_one);
        }
        for (int i = 0; i < 2; i++) {
            CoopOffer o;
            if (coop_sync_offer(e[i], &o, now_ms) && !o.accepted) coop_sync_accept(e[i], o.token);
            if (coop_sync_copy_wanted(e[i])) coop_sync_copied(e[i], 1);
        }
    }
    CHECK(coop_sync_open(e[0]) && coop_sync_open(e[1]));
    coop_sync_local(e[1], COOP_CAT_PROGRESS, 0x10001234u, 1, now_ms);
    for (int i = 0; i < 80; i++) {
        now_ms += 100;
        coop_sync_tick(e[0], now_ms, consent_send, &to_two);
        coop_sync_tick(e[1], now_ms, consent_send, &to_one);
    }
    *out_one = e[0], *out_two = e[1];
}

/* ---- Go to friend between friends already accepted (the second step of the same decision): the temporary capability and A's journey to B rest on the
   room's terms and on B, not on the whole offer. A newcomer (silent, identified, accepted by A), the maker admitting it, and a leave of another member move
   none of it; the durable capability still waits for the whole offer; the terms and B's own binding still end the journey. */
static int travel_write(void *game, const void *payload) { (void)game; (void)payload; return 1; }
static int travel_works(const CoopGameplayTicket *t) { int op = 0; return coop_gameplay_dispatch(&G.gameplay, t, &op, sizeof op, NULL); }
#define TEMPORARY_NOW() ((G.gameplay.context.capabilities & COOP_GAMEPLAY_TEMPORARY) != 0)
#define DURABLE_NOW() ((G.gameplay.context.capabilities & COOP_GAMEPLAY_DURABLE) != 0)

static void relax_engines(Mesh *m, int temporary, int warp) {
    uint8_t seed[32] = {0};
    CoopRules rules;
    coop_rules_default(&rules);
    CHECK(coop_feature_set(&rules, COOP_RULE_PRESENCE, COOP_PRESENCE_SUPPORTED) && coop_feature_set(&rules, COOP_RULE_WARP, warp));
    for (int id = 1; id <= 3; id++) {
        m->e[id] = coop_sync_new((uint64_t)id, 77);
        seed[0] = (uint8_t)id, coop_sync_seed(m->e[id], seed);
        char name[8];
        snprintf(name, sizeof name, "P%d", id);
        coop_sync_name(m->e[id], name);
        coop_sync_temporary(m->e[id], temporary);
        coop_sync_settings(m->e[id], &rules, id == 1);
    }
    m->present[1] = m->present[2] = 1;
    mesh_roster(m);
    mesh_run(m, 4000);
    G.eng = m->e[1];
    G.gameplay = (CoopGameplay){0};
    G.kit_offer = G.kit_epoch = 0, G.kit_session = 0, G.kit_generation = 0;
    G.bound = G.gate = G.loaded = 1, G.save_generation = G.area_generation = 1, G.presence = 0;
    memset(&current_view, 0, sizeof current_view);
    mesh_live(m);
    G.view = current_view;
}

static void check_consent_relax_publication(void) {
    Mesh m = {0};
    relax_engines(&m, 0, 1);
    const CoopGameplayWriter travel = {COOP_GAMEPLAY_VERSION, sizeof travel, COOP_GAMEPLAY_TRAVEL, COOP_GAMEPLAY_TEMPORARY, sizeof(int), travel_write};
    CHECK(coop_gameplay_register(&G.gameplay, &travel));
    CoopOffer o;
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && coop_sync_accept(m.e[1], o.token));
    coop_sync_copied(m.e[1], 1);
    publish_members();
    gameplay_context_locked();
    CoopGameplayTicket tb, tc;
    CHECK(TEMPORARY_NOW() && DURABLE_NOW() && G.gameplay.context.offer && G.gameplay.context.rules_epoch && G.gameplay.context.terms);
    CHECK(coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_TRAVEL, 2, 202, &tb) && travel_works(&tb));

    /* C appears: in the frame before the engine hears of it, then in the engine for a moment (the offer waits), silent for good, identified and waiting */
    m.present[3] = 1, m.silent = 1u << 3;
    mesh_live(&m);
    gameplay_context_locked();
    CHECK(TEMPORARY_NOW() && travel_works(&tb));
    mesh_roster(&m);
    G.view = current_view;
    publish_members();   /* (the session thread's publication can only narrow: the durable capability and the offer's numbers go, the journey does not) */
    CHECK(TEMPORARY_NOW() && travel_works(&tb) && !DURABLE_NOW() && !G.gameplay.context.offer && !G.gameplay.context.rules_epoch);
    gameplay_context_locked();
    CHECK(TEMPORARY_NOW() && travel_works(&tb) && !DURABLE_NOW() && !G.gameplay.context.offer);
    mesh_run(&m, 2000);
    publish_members();
    gameplay_context_locked();
    CHECK(TEMPORARY_NOW() && travel_works(&tb) && !DURABLE_NOW());
    mesh_run(&m, 9000);
    publish_members();
    gameplay_context_locked();
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && o.unidentified == 1 && !o.accepted && o.terms);
    CHECK(TEMPORARY_NOW() && travel_works(&tb) && !DURABLE_NOW() && !G.gameplay.context.accepted_session[3]);
    m.silent = 0;
    mesh_run(&m, 4000);
    publish_members();
    gameplay_context_locked();
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && !o.unidentified && !o.accepted && o.pending == 1 && o.terms == G.gameplay.context.terms);
    CHECK(TEMPORARY_NOW() && travel_works(&tb) && !DURABLE_NOW());

    /* A accepts C: the whole offer is accepted again, so is the durable capability (with its offer and epoch); B's ticket is not touched, nor by the maker admitting C */
    CHECK(coop_sync_accept(m.e[1], o.token));
    publish_members();
    gameplay_context_locked();
    CHECK(TEMPORARY_NOW() && DURABLE_NOW() && G.gameplay.context.offer == o.token && G.gameplay.context.accepted_session[3] == 303 && travel_works(&tb));
    mesh_run(&m, 3000);
    publish_members();
    gameplay_context_locked();
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && o.accepted && G.gameplay.context.rules_epoch == o.rules.epoch && travel_works(&tb));
    CHECK(coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_TRAVEL, 3, 303, &tc) && travel_works(&tc));

    /* C leaves: B's journey goes on (its offer's number moved, nothing else); C's own ticket ended with it */
    m.present[3] = 0;
    mesh_live(&m);
    publish_members();
    gameplay_context_locked();
    CHECK(TEMPORARY_NOW() && travel_works(&tb) && !travel_works(&tc));
    mesh_roster(&m);
    G.view = current_view;
    publish_members();
    CHECK(TEMPORARY_NOW() && travel_works(&tb) && !travel_works(&tc) && !DURABLE_NOW());
    gameplay_context_locked();
    CHECK(TEMPORARY_NOW() && travel_works(&tb) && DURABLE_NOW());

    /* B leaves: its journey ends, in the frame before the engine hears of it too; the capability stays for whoever else is accepted */
    m.present[2] = 0;
    mesh_live(&m);
    publish_members();
    CHECK(!travel_works(&tb) && !G.gameplay.context.accepted_session[2]);
    gameplay_context_locked();
    CHECK(!travel_works(&tb) && TEMPORARY_NOW());
    mesh_roster(&m);
    G.view = current_view;
    publish_members();
    gameplay_context_locked();
    CHECK(!travel_works(&tb) && TEMPORARY_NOW() && G.presence);

    /* the rules change: the terms are withdrawn, so is everything; accepted again with Go to friend off, the capability stays away */
    CoopRules off;
    coop_rules_default(&off);
    CHECK(coop_feature_set(&off, COOP_RULE_PRESENCE, COOP_PRESENCE_SUPPORTED) && coop_feature_set(&off, COOP_RULE_WARP, 0));
    coop_sync_settings(m.e[1], &off, 1);
    mesh_run(&m, 3000);
    publish_members();
    CHECK(!G.gameplay.context.capabilities && !G.presence);
    CHECK(coop_sync_offer(m.e[1], &o, now_ms) && coop_sync_accept(m.e[1], o.token));
    publish_members();
    gameplay_context_locked();
    CHECK((G.gameplay.context.capabilities & COOP_GAMEPLAY_PRESENTATION) && !TEMPORARY_NOW() && G.presence);

    G.eng = NULL;
    for (int id = 1; id <= 3; id++) coop_sync_free(m.e[id]);
    if (!failures) puts("PASS: Go to friend: the temporary capability and B's journey rest on the terms and on B: a newcomer, an admission and a leave of another move nothing; B's leave and the rules end it");
}

static void check_accept_log(int mode) {
    CoopSync *one = coop_sync_new(1, 77), *two = coop_sync_new(2, 77);
    uint8_t seed[32] = {1};
    coop_sync_seed(one, seed);
    seed[0] = 2, coop_sync_seed(two, seed);
    coop_sync_name(one, "One"), coop_sync_name(two, "Two");
    const int ids[] = {1, 2};
    const uint64_t sessions[] = {101, 202};
    CoopRules rules;
    coop_rules_default(&rules);
    CHECK(coop_feature_set(&rules, COOP_RULE_ROOM_MODE, mode));
    coop_sync_settings(one, &rules, 1), coop_sync_settings(two, &rules, 0);
    coop_sync_room(one, "CONSENT", 1, ids, sessions, 2, 1, now_ms);
    coop_sync_room(two, "CONSENT", 2, ids, sessions, 2, 1, now_ms);
    ConsentLink to_one = {one, 2}, to_two = {two, 1};
    G.eng = one, G.logged = 0, G.logged_unid = 0, G.said_disagree = 0, G.pub_contrib_at = 0;
    current_view = (CoopView){.state = COOP_JOINED, .self = 1, .session = 101, .n = 2,
                             .member = {{.id = 1, .session = 101}, {.id = 2, .session = 202}}};
    G.view = current_view;
    const int failed_before = failures;
    for (int copied = 0; copied < 2; copied++) {
        if (copied) {
            coop_sync_copied(one, 1);
            CHECK(coop_sync_open(one) == (mode == COOP_ROOM_COOP));
            CHECK(coop_feature_set(&rules, 249, 17));   /* a new signed offer on the already-copied save */
            coop_sync_settings(one, &rules, 1);
        }
        for (int i = 0; i < 60; i++) {
            now_ms += 100;
            coop_sync_tick(one, now_ms, consent_send, &to_two);
            coop_sync_tick(two, now_ms, consent_send, &to_one);
        }
        CoopOffer offer;
        CHECK(coop_sync_offer(one, &offer, now_ms) && !offer.accepted);
        G.want_accept = offer.token;
        logat = 0, logbuf[0] = 0;
        offer_update(now_ms);   /* the production menu-accept path, not a reconstructed log expression */
        fputs(logbuf, stdout);
        CHECK(!G.want_accept && G.pub.accepted);
        CHECK(coop_sync_copy_wanted(one) == !copied);
        CHECK(G.open == (copied && mode == COOP_ROOM_COOP));
        CHECK(strstr(logbuf, "coop: sync: room accepted (in the menu); "));
        if (mode == COOP_ROOM_PVP_SETUP) {
            CHECK(strstr(logbuf, "PvP setup only; no progress is shared"));
            CHECK(!strstr(logbuf, "values from it are applied"));
        } else {
            CHECK(strstr(logbuf, copied ? "values from it are applied" : "the save is copied first"));
            CHECK(!strstr(logbuf, "PvP setup"));
        }
    }
    G.eng = NULL;
    coop_sync_free(one), coop_sync_free(two);
    if (failures == failed_before)
        printf("PASS: %s acceptance log before and after a completed copy\n", mode == COOP_ROOM_PVP_SETUP ? "PvP setup" : "Co-op");
}

/* ---- Game Over's "Try Again": the player's last save, the same file, loaded again while in a room ----
   The game reads that file's progress.sav (the loader opens it twice), sets the loading Bool while it loads, puts the play clock back to the saved
   total, builds the scene again (a scene change flag) and clears the Bool; play starts at the next tick of the clock. These checks run it through the
   real present (gate, bind, apply) with two real engines in one room, the player's own and a friend's that holds a flag this game lacks.
   FINDING: see the comment before check_try_again. */
static struct {
    Ctx *c;
    uint64_t total, loading, transition[4];
    uint32_t clock;
    CoopSync *one, *two;       /* this game (under test) and its friend's */
    ConsentLink to_two, to_one;
    unsigned copies;           /* the copies of the save this game made */
    unsigned applied_in_load;  /* the values the present applied while the last load was under way */
} RL;

static void rl_pump(unsigned rounds) {
    for (unsigned i = 0; i < rounds; i++) {
        now_ms += 100;
        coop_sync_tick(RL.one, now_ms, consent_send, &RL.to_two);
        coop_sync_tick(RL.two, now_ms, consent_send, &RL.to_one);
        offer_update(now_ms);
    }
}
/* the maker and its friend accept what the room offers, and the copy this game waits for is made (the menu's Accept and the copy thread) */
static void rl_settle(void) {
    for (int round = 0; round < 4; round++) {
        rl_pump(20);
        CoopOffer o;
        if (coop_sync_offer(RL.two, &o, now_ms) && !o.accepted) coop_sync_accept(RL.two, o.token);
        if (coop_sync_copy_wanted(RL.two)) coop_sync_copied(RL.two, 1);
        if (coop_sync_offer(RL.one, &o, now_ms) && !o.accepted) G.want_accept = o.token, offer_update(now_ms);
        if (coop_sync_copy_wanted(RL.one)) coop_sync_copied(RL.one, 1), RL.copies++, offer_update(now_ms);
    }
}
static void rl_present(void) { now_ms += 1000, hos_oot_coop_present(RL.c); }   /* a second with the play clock standing */
static void rl_play(unsigned seconds) {
    for (unsigned i = 0; i < seconds; i++) {
        now_ms += 1000, st(RL.total + I_CURRENT, ++RL.clock, 4);
        rl_pump(1);
        hos_oot_coop_present(RL.c);
    }
}
static void rl_wait(unsigned seconds) { for (unsigned i = 0; i < seconds; i++) rl_play(1), rl_pump(9); }   /* the room's messages take a few digests */
static void rl_title(void) {
    hos_oot_coop_rom_open("content:/Event/EventFlow/TitleEvent.bfevfl.zs");
    rl_present();
}
/* Link dies: the Game Over screen, the play clock standing */
static void rl_gameover(void) { for (int i = 0; i < 4; i++) rl_present(); }
static void rl_files(int slot) {
    char path[64];
    snprintf(path, sizeof path, "save:/slot_%02d/progress.sav", slot);
    hos_oot_coop_rom_open(path), hos_oot_coop_rom_open(path);
}
/* the game writes a file of the save folder (an autosave, the System menu's Save): host/nn_fs.c tells co-op of every one opened for writing */
static void rl_written(int slot) {
    char path[64];
    snprintf(path, sizeof path, "save:/slot_%02d/progress.sav", slot);
    hos_oot_coop_save_written(path);
}
/* the game loads a save: slot is the file it reads (none: no read of a save file was seen), written the file it writes meanwhile (none: -1), saved
   the play clock the save holds; the present is called with the clock standing, then the Bool clears and play starts at the next tick */
static void rl_load(int slot, uint32_t saved, int written) {
    if (slot >= 0) rl_files(slot);
    if (written >= 0) rl_written(written);
    st(RL.loading + B_CURRENT, 1, 1);
    const unsigned before = applies;
    for (int i = 0; i < 3; i++) rl_present();
    RL.clock = saved, st(RL.total + I_CURRENT, saved, 4);
    st(RL.transition[2] + B_CURRENT, 1, 1);
    rl_present();
    st(RL.transition[2] + B_CURRENT, 0, 1), st(RL.loading + B_CURRENT, 0, 1);
    RL.applied_in_load = applies - before;
    rl_play(2);
}
static CoopOffer rl_offer(void) {
    CoopOffer o;
    memset(&o, 0, sizeof o);
    CHECK(coop_sync_offer(RL.one, &o, now_ms));
    return o;
}
/* the acceptance and the copy stand: the same offer (its number is the same), the same terms (the number Go to friend and the chat stand on), no new
   copy wanted or made, the friend still accepted and shown */
static int rl_kept(const CoopOffer *then, unsigned copies) {
    const CoopOffer now = rl_offer();
    const int ok = now.accepted && now.token == then->token && now.terms && now.terms == then->terms && !now.new_save && now.copy == 1 &&
                   coop_sync_open(RL.one) && !coop_sync_copy_wanted(RL.one) && RL.copies == copies && (accepted_members & (1u << 2)) && G.open;
    if (!ok)
        fprintf(stderr, "not kept: accepted %d, same number %d, terms %u (were %u), new save %d, copy %d, open %d, copy wanted %d, copies %u (was %u), members %#x, G.open %d\n",
                now.accepted, now.token == then->token, now.terms, then->terms, now.new_save, now.copy, coop_sync_open(RL.one), coop_sync_copy_wanted(RL.one),
                RL.copies, copies, accepted_members, G.open);
    return ok;
}
/* another save: a new offer, nothing accepted (no terms either), no copy, the friend no longer shown, nothing taken until it is accepted */
static int rl_new_offer(const CoopOffer *then, unsigned copies) {
    const CoopOffer now = rl_offer();
    const int ok = !now.accepted && !now.terms && now.new_save && now.token != then->token && now.copy == 0 && !coop_sync_open(RL.one) &&
                   RL.copies == copies && !(accepted_members & (1u << 2)) && !G.open;
    if (!ok)
        fprintf(stderr, "not a new offer: accepted %d, terms %u, new save %d, same number %d, copy %d, open %d, copies %u (was %u), members %#x, G.open %d\n",
                now.accepted, now.terms, now.new_save, now.token == then->token, now.copy, coop_sync_open(RL.one), RL.copies, copies, accepted_members, G.open);
    return ok;
}
/* the player starts a save through the title screen (a new offer when a room is open: it is accepted and copied here), plays on, and the friend's
   flag reaches this game */
static void rl_start(int slot, uint32_t saved, int write_after) {
    rl_title();
    rl_load(slot, saved, write_after);
    rl_settle();
    rl_wait(6);
}

/* What d12 does today, from the run of these checks on it (docs/coop.md, "What joining a room means for your save"): a Try Again DROPS the acceptance.
   The reload moves the play clock back (and sets the loading Bool); the gate unbinds ("another save was loaded"), and the next bind goes through
   coop_sync_rebind, which counts a bind after the first as another save: it takes the generation of the save (save_gen) up, and every acceptance record
   (acc_save_gen, the copy's copy_gen) belongs to the old one. So after the reload the offer is a new one ("another save is played in the room"): not
   accepted, another number, no terms (Go to friend and the chat stop standing on them), no copy, the friend out of the accepted mask, nothing is taken
   from the room, and accepting copies the whole save folder to coop-backup again. The maker's terms were never touched: the rules and the key it
   pinned are as they were; it is only the save that counts as another. Nothing is applied while the game loads (the gate is closed), and once
   accepted again the friend's flag is handed again (the merged state is forgotten at every bind), so the loss is the acceptance and a second copy,
   not progress.
   What must hold (the user's decision of 16 November: Game Over's Try Again keeps the room's acceptance): the same file loaded again, with no title
   screen between, is the same save: the acceptance, the offer's number, the terms and the copy stand and no copy is made again. A different file, a
   file nobody played, a load whose file was not seen, the title screen between (Continue, New Game), another room, another rule or key each still
   need a new offer. What the merged state held is forgotten and learned again as at any bind: the room's values are handed again, only raised. */
static void check_try_again(Ctx *c) {
    const int failed_before = failures;
    memset(&RL, 0, sizeof RL);
    RL.c = c;
    RL.total = entry_lookup(mgr, C_UINT, INT_SIZE, F_PLAY_CLOCK);
    if (!RL.total) RL.total = add(2, F_PLAY_CLOCK, 8, 0, 0, 0);
    RL.loading = entry_lookup(mgr, C_BOOL, BOOL_SIZE, F_LOADING);
    for (int i = 0; i < 4; i++) RL.transition[i] = entry_lookup(mgr, C_BOOL, BOOL_SIZE, transition_flags[i]);
    CHECK(RL.total && RL.loading && RL.transition[0] && RL.transition[1] && RL.transition[2] && RL.transition[3]);
    CHECK(must(plain[2])->cat == COOP_CAT_PROGRESS && ld(must(plain[2])->addr + B_CURRENT, 1) == 0);   /* a progress flag this game lacks */
    if (failures != failed_before) return;

    static const uint8_t index_key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t seed[32] = {1};
    const int ids[] = {1, 2};
    const uint64_t sessions[] = {101, 202};
    CoopRules rules;
    coop_rules_default(&rules);
    CoopSync *e[2] = {RL.one = coop_sync_new(1, G.schema), RL.two = coop_sync_new(2, G.schema)};
    for (int i = 0; i < 2; i++) {
        seed[0] = (uint8_t)(i + 1);
        coop_sync_index_key(e[i], index_key), coop_sync_seed(e[i], seed), coop_sync_limits(e[i], limit_fn, NULL);   /* (both games share one table) */
        coop_sync_name(e[i], i ? "Two" : "One");
        coop_sync_settings(e[i], &rules, i == 0);
        coop_sync_room(e[i], "TRYAGN", i + 1, ids, sessions, 2, 1, now_ms);
    }
    coop_sync_rebind(RL.two);   /* (the friend's own game plays a save) */
    RL.to_one = (ConsentLink){RL.one, 2}, RL.to_two = (ConsentLink){RL.two, 1};
    current_view = (CoopView){.state = COOP_JOINED, .self = 1, .session = 101, .n = 2,
                             .member = {{.id = 1, .session = 101}, {.id = 2, .session = 202}}};
    G.view = current_view, accepted_members = 0;
    G.logged = 0, G.logged_unid = 0, G.said_disagree = 0, G.pub_contrib_at = 0, G.want_accept = 0;
    G.eng = RL.one, apply_engine = RL.one, taken = 0;
    G.state = ST_ON, G.on = 1, G.probe = 0, G.bound = 0, G.loaded = 0, G.looked = 1, G.titles = title_starts, G.clock = 0, G.clock_at = 0, G.clock_entry = 0;
    const uint64_t events_holder = galloc(8), events = galloc(112);
    st(0x84c9e090ULL, events_holder, 8), st(events_holder, events, 8), st(events + 104, 0, 8);   /* (no event plays: what the room has is set) */
    st(RL.loading + B_CURRENT, 0, 1);
    for (int i = 0; i < 4; i++) st(RL.transition[i] + B_CURRENT, 0, 1);

    /* the player starts file 0 from the title screen: accepted, copied once, and the friend's flag arrives */
    RL.clock = 5000;
    rl_title();
    rl_load(0, RL.clock, -1);
    CHECK(G.bound);
    rl_settle();
    coop_sync_local(RL.two, COOP_CAT_PROGRESS, plain[2], 1, now_ms);
    rl_wait(8);
    CoopOffer first = rl_offer();
    CHECK(first.accepted && first.copy == 1 && coop_sync_open(RL.one) && RL.copies == 1 && (accepted_members & (1u << 2)));
    CHECK(taken == 1 && took[0].hash == plain[2] && took[0].value == 1 && took[0].cat == COOP_CAT_PROGRESS && !took[0].pool);

    /* Try Again, twice and then with the play clock where it was (the same second): the same file, no title screen between. The room's acceptance and
       the copy stand; nothing is applied while the game loads; the friend's flag, which the game's own save does not have, is handed again after it */
    for (int again = 0; again < 3; again++) {
        const uint64_t generation = G.save_generation;
        const unsigned copies = RL.copies, taken_before = taken;
        logat = 0, logbuf[0] = 0;
        rl_gameover();
        rl_load(0, again == 2 ? RL.clock : 5004, -1);
        CHECK(RL.applied_in_load == 0);
        rl_wait(10);
        CHECK(rl_kept(&first, copies));
        CHECK(G.save_generation != generation);   /* the world was built again: a ticket for the old one (Go to friend, the kit) ends */
        CHECK(taken == taken_before + 1 && took[taken_before].hash == plain[2] && took[taken_before].value == 1);   /* only what the reload lost */
        CHECK(coop_sync_caught_up(RL.one));
        {
            const CoopOffer now = rl_offer();   /* the maker's terms stand either way: the same rules and the key that signs them; only the save can differ */
            CHECK(now.rules.epoch == first.rules.epoch && !strcmp(now.maker_key, first.maker_key) && now.maker_key[0] && now.n == first.n);
        }
        CHECK(strstr(logbuf, "coop: sync: the same save was loaded again (slot 00"));
        CHECK(!strstr(logbuf, "another save is played in the room") && !strstr(logbuf, "nothing from the room is applied to this game until you accept it"));
    }

    /* not the same save: each is a new offer, with the acceptance and the copy of the one before it gone, and nothing taken until it is accepted */
    {
        static const struct { const char *what; int slot, title; uint32_t clock; } other[] = {
            {"another file", 3, 0, 5004},
            {"the same file through the title screen", 0, 1, 5004},
            {"a load whose file was not seen", -1, 0, 5004},
            {"a new game", -1, 1, 0},
        };
        for (unsigned k = 0; k < sizeof other / sizeof *other; k++) {
            rl_start(0, 5000, -1);
            const CoopOffer then = rl_offer();
            const unsigned copies = RL.copies, taken_before = taken;
            CHECK(then.accepted && rl_kept(&then, copies));
            rl_gameover();
            if (other[k].title) rl_title();
            rl_load(other[k].slot, other[k].clock, -1);
            CHECK(RL.applied_in_load == 0);
            rl_wait(6);
            if (!rl_new_offer(&then, copies)) fprintf(stderr, "  (%s)\n", other[k].what), failures++;
            CHECK(taken == taken_before);
            rl_settle();
            rl_wait(6);
            const CoopOffer again = rl_offer();
            CHECK(again.accepted && again.copy == 1);                 /* accepted again, */
            CHECK(RL.copies == copies + 1);                           /* copied again, */
            CHECK(taken == taken_before + 1);                         /* and the friend's flag handed again */
            if (taken != taken_before + 1) fprintf(stderr, "(%s: taken %u, was %u)\n", other[k].what, taken, taken_before);
        }
    }

    /* the maker changed a rule, or the player went to another room, since the acceptance: a reload accepts nothing */
    for (int what = 0; what < 2; what++) {
        rl_start(0, 5000, -1);
        const unsigned taken_before = taken;
        if (what == 0) {
            CHECK(coop_feature_set(&rules, 249, 17 + what));
            coop_sync_settings(RL.one, &rules, 1);
        } else {
            coop_sync_room(RL.one, "TRYAG2", 1, ids, sessions, 2, 1, now_ms), coop_sync_room(RL.two, "TRYAG2", 2, ids, sessions, 2, 1, now_ms);
        }
        rl_pump(60);
        CHECK(!rl_offer().accepted);
        rl_gameover();
        rl_load(0, 5004, -1);
        rl_wait(6);
        const CoopOffer after = rl_offer();
        CHECK(!after.accepted && !after.terms);                   /* no terms stand (the friend's identity stays accepted by the keep rule when only a rule moved) */
        CHECK(!coop_sync_open(RL.one) && !G.open);
        CHECK(taken == taken_before);
        if (what == 1) CHECK(!(accepted_members & (1u << 2)));    /* another room starts everything anew */
        rl_settle();
    }

    /* the game's last save is the file it wrote last, not always the one it loaded (a save to another slot from the System menu): the files this
       game played in the room are one save, whichever of them Try Again reads; a file it never played, or one it wrote after reading it as another
       save's, is another */
    {
        rl_start(0, 5000, -1);
        CoopOffer then = rl_offer();
        unsigned copies = RL.copies;
        rl_written(3);
        rl_gameover(), rl_load(3, 5004, -1), rl_wait(6);
        CHECK(rl_kept(&then, copies));
        rl_gameover(), rl_load(0, 5004, -1), rl_wait(6);
        CHECK(rl_kept(&then, copies));
        rl_gameover(), rl_load(5, 5004, -1), rl_wait(6);   /* never played, never written: another save */
        CHECK(rl_new_offer(&then, copies));
        rl_settle();

        rl_start(0, 5000, -1);
        then = rl_offer(), copies = RL.copies;
        rl_written(3);
        rl_gameover(), rl_load(5, 5004, 5), rl_wait(6);   /* it saved to the file it just loaded: that does not make it the first save's */
        CHECK(rl_new_offer(&then, copies));
        rl_settle();
        rl_wait(6);
        then = rl_offer(), copies = RL.copies;
        rl_gameover(), rl_load(5, 5004, -1), rl_wait(6);   /* now it is the save played: Try Again keeps it */
        CHECK(rl_kept(&then, copies));
        rl_gameover(), rl_load(0, 5004, -1), rl_wait(6);   /* and the first one is another save */
        CHECK(rl_new_offer(&then, copies));
        rl_settle();
    }

    G.eng = NULL, apply_engine = NULL, G.bound = 0;
    st(0x84c9e090ULL, 0, 8);   /* (the event manager is not readable again: the next block reads that as an event playing) */
    memset(&current_view, 0, sizeof current_view), memset(&G.view, 0, sizeof G.view), accepted_members = 0;
    coop_sync_free(RL.one), coop_sync_free(RL.two);
    if (failures == failed_before)
        printf("PASS: Game Over's Try Again keeps the room's acceptance and the copy of the save (the same file, no title screen), hands the room's values again, and nothing else does\n");
}

static int occurrences(const char *text, const char *what) {
    int n = 0;
    for (const char *at = text; (at = strstr(at, what)) != NULL; at++) n++;
    return n;
}

/* ---- a dungeon's map, compass or boss key the room gave. The minimap and the Map page draw from the HUD screen's own copy of them, which the game
   reads in only at the screen's init and in its refresh, so a flag set during play reaches neither (the receiver's minimap stayed blank until the
   Map page or a room load). progress_write notes such a write (hud_note) and the game's HUD refresh is owed 300 ms after the last one, once, while Link
   is in play and no event plays: host/oot_hud_refresh.c runs it at the HUD screen's own next update (tests/test_hud_refresh.py). */
static void check_hud_refresh(Ctx *c) {
    /* the members of a dungeon's struct, by the hashes of their names (IsGetMap, IsGetCompass, IsGetBossKey) and the small keys beside them */
    const uint32_t member_map = 0x58aeb8fbu, member_compass = 0xc7692e3fu, member_boss_key = 0x5fb83617u;
    const uint32_t d1 = 0x61000001u, d2 = 0x61000002u;
    const uint32_t b_map1 = 0x62000001u, b_compass1 = 0x62000002u, b_key1 = 0x62000003u, b_other1 = 0x62000004u, b_map2 = 0x62000005u,
                   b_plain = 0x62000006u, b_map3 = 0x62000007u;
    make_database();
    add(0, b_map1, 8, 0, 0, 0), add(0, b_compass1, 8, 0, 0, 0), add(0, b_key1, 8, 0, 0, 0), add(0, b_other1, 8, 0, 0, 0);
    const uint64_t e_map2 = add(0, b_map2, 8, 0, 0, 0);
    add(0, b_plain, 8, 0, 0, 0), add(0, b_map3, 8, 0, 0, 0);
    add(1, I_KEYS, 8, 0, 0, 0);
    {
        const uint32_t top[][2] = {{0x5301, d1}, {0x5302, d2}};
        const uint32_t first[][2] = {{member_map, b_map1}, {member_compass, b_compass1}, {member_boss_key, b_key1}, {M_SMALL_KEYS, I_KEYS},
                                     {0x5303, b_other1}};
        const uint32_t second[][2] = {{member_map, b_map2}, {0x5304, b_map3}};   /* (a member of another name holding a flag of the same kind) */
        add_struct(S_DUNGEON, top, 2), add_struct(d1, first, 5), add_struct(d2, second, 2);
    }
    CHECK(build_table(c, mgr) == 1);
    const uint64_t events_holder = galloc(8), events = galloc(112);   /* the event manager: [[0x84c9e090] + 104] is the playing event */
    st(0x84c9e090ull, events_holder, 8), st(events_holder, events, 8), st(events + 104, 0, 8);
    G.eng = NULL, G.bound = 0, G.playing = 1;
    ProgressWrite w = {.ctx = c, .mgr = mgr};
    const CoopApply map1 = {0, COOP_CAT_PROGRESS, b_map1, 1}, compass1 = {0, COOP_CAT_PROGRESS, b_compass1, 1},
                    key1 = {0, COOP_CAT_PROGRESS, b_key1, 1}, map2 = {0, COOP_CAT_PROGRESS, b_map2, 1},
                    other1 = {0, COOP_CAT_PROGRESS, b_other1, 1}, ordinary = {0, COOP_CAT_PROGRESS, b_plain, 1},
                    map3 = {0, COOP_CAT_PROGRESS, b_map3, 1};
#define OWED() hos_oot_coop_hud_due(c)
    const char *asked = "coop: sync: a dungeon map, compass or boss key came from the room: the game's HUD refresh is asked for at the HUD screen's next update, 300 ms after the last one";
    now_ms = 9000000, nsets = 0, logat = 0, logbuf[0] = 0;
    CHECK(OWED() == 0);   /* nothing written: nothing owed */

    /* one map: nothing before 300 ms after it, the refresh then, once; the line is said once for the period */
    CHECK(progress_write(&w, &map1) == 1 && nsets == 1);
    CHECK(OWED() == 0);
    now_ms += 299;
    CHECK(OWED() == 0);
    now_ms += 1;
    CHECK(OWED() == 1);
    CHECK(OWED() == 0);
    now_ms += 60000;
    CHECK(OWED() == 0);
    CHECK(occurrences(logbuf, asked) == 1);

    /* the compass alone and the boss key alone are owed the same (each a period of its own, said once each) */
    logat = 0, logbuf[0] = 0;
    CHECK(progress_write(&w, &compass1) == 1);
    now_ms += 299;
    CHECK(OWED() == 0);
    now_ms += 1;
    CHECK(OWED() == 1 && OWED() == 0);
    CHECK(progress_write(&w, &key1) == 1);
    now_ms += 299;
    CHECK(OWED() == 0);
    now_ms += 1;
    CHECK(OWED() == 1 && OWED() == 0);
    CHECK(occurrences(logbuf, asked) == 2);

    /* writes within the delay move it: owed 300 ms after the last, still once (a map, then a compass 200 ms later, then a boss key 100 ms later) */
    logat = 0, logbuf[0] = 0, nsets = 0;
    CHECK(progress_write(&w, &map1) == 1);
    now_ms += 200;
    CHECK(progress_write(&w, &compass1) == 1 && OWED() == 0);
    now_ms += 100;
    CHECK(progress_write(&w, &key1) == 1 && OWED() == 0);
    now_ms += 299;   /* 599 after the first, 399 after the second, 299 after the last */
    CHECK(OWED() == 0);
    now_ms += 1;
    CHECK(OWED() == 1 && OWED() == 0);
    CHECK(nsets == 3 && occurrences(logbuf, asked) == 1);   /* three writes, one period, one line */
    now_ms += 1000;
    CHECK(progress_write(&w, &map2) == 1);   /* the next period: owed again, and said again */
    now_ms += 300;
    CHECK(OWED() == 1 && OWED() == 0);
    CHECK(occurrences(logbuf, asked) == 2);

    /* what is not a map, compass or boss key: nothing owed (another flag of the dungeon's struct, a plain flag, a flag under another member's name) */
    nsets = 0;
    CHECK(progress_write(&w, &other1) == 1 && progress_write(&w, &ordinary) == 1);
    now_ms += 60000;
    CHECK(nsets == 2 && OWED() == 0);
    CHECK(progress_write(&w, &map3) == 1);   /* (a Bool of a dungeon's struct under a member that is none of the three) */
    now_ms += 60000;
    CHECK(OWED() == 0);

    /* a write the game did not need (its own value is there: the setter is not called) is not a write */
    st(e_map2 + B_CURRENT, 1, 1);
    nsets = 0;
    CHECK(progress_write(&w, &map2) == 0 && nsets == 0);
    now_ms += 60000;
    CHECK(OWED() == 0);
    st(e_map2 + B_CURRENT, 0, 1);

    /* the game is not in play (a load, the title screen, a scene change, the clock standing): it waits, and is owed when play is back, once */
    CHECK(progress_write(&w, &map2) == 1);
    G.playing = 0;
    now_ms += 5000;
    CHECK(OWED() == 0);
    now_ms += 60000;
    CHECK(OWED() == 0);
    G.playing = 1;
    CHECK(OWED() == 1 && OWED() == 0);

    /* an event plays (a cutscene, a conversation, the text of a picked-up item; an event manager that does not read counts as one): it waits */
    CHECK(progress_write(&w, &map1) == 1);
    st(events + 104, 1, 8);
    now_ms += 1000;
    CHECK(OWED() == 0);
    st(events + 104, 0, 8);
    st(0x84c9e090ull, 0, 8);
    CHECK(OWED() == 0);
    st(0x84c9e090ull, events_holder, 8);
    CHECK(OWED() == 1 && OWED() == 0);

    /* another save was loaded (the table is let go): what was owed for the old one is dropped */
    CHECK(progress_write(&w, &map1) == 1);
    G.bound = 1;
    unbind("another save was loaded");
    now_ms += 5000;
    CHECK(OWED() == 0);
#undef OWED
    if (!failures) printf("PASS: a map, compass or boss key from the room: the game's HUD refresh owed once, 300 ms after the last write, in play and outside events\n");
}

/* ---- a chest's gift (docs/coop.md, "Known limits of progress sync"): when this player's own game turns a chest's flag on, the host tells the engine, with the start of the
   event; the room's own set of it, a flag with no event around it and a gain from before the event are not the gift. Two real engines in one room: the game under test (G.eng,
   through scan_flag, events_hold and progress_write, the host's own code) and its friend's, which makes the call the friend's host would make. A chest opened by both gives
   the pool one key, whichever of the two keys is the lower: the game under test must tell the engine, or the pool holds two. */
enum { CHEST_A = 0x20000021, CHEST_B = 0x20000022, CHEST_C = 0x20000023 };
typedef struct { char text[16384]; size_t at; } Lines;
static void line_keep(void *user, const char *line) {
    Lines *l = user;
    const size_t n = strlen(line);
    if (l->at + n + 2 < sizeof l->text) memcpy(l->text + l->at, line, n), l->at += n, l->text[l->at++] = '\n', l->text[l->at] = 0;
}
static unsigned chest_ties(const Lines *l, uint32_t chest) {
    char what[64];
    snprintf(what, sizeof what, "comes from the chest %08x", chest);
    return (unsigned)occurrences(l->text, what);
}
static void chest_pump(CoopSync *e[2], ConsentLink l[2], unsigned ms) {   /* l[0] carries e[0]'s messages to e[1], l[1] e[1]'s to e[0] */
    for (unsigned t = 0; t < ms; t += 20) {
        now_ms += 20;
        coop_sync_tick(e[0], now_ms, consent_send, &l[0]);
        coop_sync_tick(e[1], now_ms, consent_send, &l[1]);
    }
}
/* two games in one room, accepted, with three small keys each (the pool holds 3) */
static void chest_room(CoopSync *e[2], ConsentLink l[2]) {
    static const uint8_t index_key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t seed[32] = {1};
    const int ids[] = {1, 2};
    const uint64_t sessions[] = {101, 202};
    CoopRules rules;
    coop_rules_default(&rules);
    for (int i = 0; i < 2; i++) {
        e[i] = coop_sync_new((uint64_t)(i + 1), G.schema);
        seed[0] = (uint8_t)(i + 1);
        coop_sync_index_key(e[i], index_key), coop_sync_seed(e[i], seed), coop_sync_limits(e[i], limit_fn, NULL);
        coop_sync_name(e[i], i ? "Two" : "One");
        coop_sync_rebind(e[i]);
        coop_sync_settings(e[i], &rules, i == 0);
        coop_sync_room(e[i], "CHESTS", i + 1, ids, sessions, 2, 1, now_ms);
    }
    l[0] = (ConsentLink){e[1], 1}, l[1] = (ConsentLink){e[0], 2};
    for (int round = 0; round < 3; round++) {
        chest_pump(e, l, 8000);
        for (int i = 0; i < 2; i++) {
            CoopOffer o;
            if (coop_sync_offer(e[i], &o, now_ms) && !o.accepted) coop_sync_accept(e[i], o.token);
            if (coop_sync_copy_wanted(e[i])) coop_sync_copied(e[i], 1);
            coop_sync_pool_local(e[i], COOP_CAT_KEYS, I_KEYS, 3, -1, now_ms);
        }
    }
    chest_pump(e, l, 4000);
}
/* One chest event in both games, then each game's pool. mine: which engine is the game under test. late: the chest flag is read a frame after the event ended. outside: both
   games took a key from elsewhere (no event) before the event began. chain: the event ends, another begins half a second later, and the chest flag turns on at the end of that. */
typedef struct { int mine, late, outside, chain; } ChestRun;
static void chest_run(Ctx *c, ChestRun run, uint64_t events, Lines *lines, int64_t pool[2]) {
    CoopSync *e[2];
    ConsentLink l[2];
    chest_room(e, l);
    memset(lines, 0, sizeof *lines);
    coop_sync_trace(e[run.mine], line_keep, lines);
    G.eng = e[run.mine];
    GFlag *chest = must(CHEST_A);
    st(chest->addr + B_CURRENT, 0, 1), chest->last = 0, chest->room_set = 0;
    st(events + 104, 0, 8), events_forget(), G.ev_start = G.ev_end = 0;
    int32_t keys = 3;
    if (run.outside) {
        keys++;
        coop_sync_pool_local(e[0], COOP_CAT_KEYS, I_KEYS, keys, -1, now_ms), coop_sync_pool_local(e[1], COOP_CAT_KEYS, I_KEYS, keys, -1, now_ms);
        chest_pump(e, l, 3000);
    }
    st(events + 104, 1, 8);   /* both press A: the chest's event begins */
    now_ms += 100, events_hold(c, now_ms);
    const uint64_t began = now_ms;
    chest_pump(e, l, 1400);
    keys++;   /* the item is given: both games' keys rise before either's chest flag turns on */
    coop_sync_pool_local(e[run.mine], COOP_CAT_KEYS, I_KEYS, keys, -1, now_ms);
    coop_sync_pool_local(e[1 - run.mine], COOP_CAT_KEYS, I_KEYS, keys, -1, now_ms);
    chest_pump(e, l, 1400);
    if (run.chain) {   /* the event ends and another begins at once: one chain */
        st(events + 104, 0, 8), events_hold(c, now_ms);
        chest_pump(e, l, 500);
        st(events + 104, 1, 8), events_hold(c, now_ms);
        chest_pump(e, l, 1000);
    }
    st(events + 104, 0, 8);   /* the event ends and the game turns the chest's flag on */
    st(chest->addr + B_CURRENT, 1, 1);
    if (run.late) events_hold(c, now_ms), now_ms += 33;
    scan_flag(c, mgr, chest, now_ms);
    if (!run.late) events_hold(c, now_ms);
    coop_sync_chest(e[1 - run.mine], CHEST_A, began, now_ms);   /* (the friend's host does what this host did) */
    chest_pump(e, l, 8000);
    for (int i = 0; i < 2; i++) coop_sync_pool(e[i], I_KEYS, &pool[i]);
    G.eng = NULL;
    coop_sync_free(e[0]), coop_sync_free(e[1]);
}
static void check_chests(Ctx *c) {
    const uint32_t d1 = 0x61000001u;
    make_database();
    add(0, CHEST_A, 8, 0, 0, 0), add(0, CHEST_B, 8, 0, 0, 0), add(0, CHEST_C, 8, 0, 0, 0);
    add(1, I_KEYS, 8, 0, 0, 3);
    {
        const uint32_t top[][2] = {{0x5301, d1}}, forest[][2] = {{M_SMALL_KEYS, I_KEYS}};
        const uint32_t chests[][2] = {{0x5601, CHEST_A}, {0x5602, CHEST_B}, {0x5603, CHEST_C}};
        add_struct(S_DUNGEON, top, 1), add_struct(d1, forest, 1), add_struct(S_TREASURE_BOX, chests, 3);
    }
    CHECK(build_table(c, mgr) == 1);
    /* the table: the members of the chests' struct are chest flags (progress, shared); the others are not */
    GFlag *chest = must(CHEST_A);
    CHECK(chest && chest->chest && chest->cat == COOP_CAT_PROGRESS && !chest->is_int && !chest->room_set);
    CHECK(must(CHEST_B)->chest && must(CHEST_C)->chest && !must(plain[0])->chest && !must(I_KEYS)->chest);
    CHECK(G.nchests == 3);   /* read every frame, in the order of the table */
    for (int i = 0; i < G.nchests; i++) CHECK(G.flags[G.chests[i]].chest);
    const uint64_t events_holder = galloc(8), events = galloc(112);   /* the event manager: [[0x84c9e090] + 104] is the playing event */
    st(0x84c9e090ull, events_holder, 8), st(events_holder, events, 8), st(events + 104, 0, 8);
    G.trace = 1;
    now_ms = 20000000;

    /* a chest opened by both: the pool holds one key, whichever of the two keys is the lower, however the host sees the flag (the frame the event ends, a frame later) */
    for (int mine = 0; mine < 2; mine++)
        for (int late = 0; late < 2; late++) {
            Lines lines;
            int64_t pool[2] = {-1, -1};
            logat = 0, logbuf[0] = 0;
            chest_run(c, (ChestRun){.mine = mine, .late = late}, events, &lines, pool);
            CHECK(pool[0] == 4 && pool[1] == 4);
            CHECK(chest_ties(&lines, CHEST_A) == 1);   /* the game under test tied the gift to the chest, once */
            CHECK(strstr(logbuf, "was opened here") != NULL);
        }
    /* the keys both took from elsewhere before are kept: the gift is what was gained since the event began, not the last few gains */
    for (int mine = 0; mine < 2; mine++) {
        Lines lines;
        int64_t pool[2] = {-1, -1};
        chest_run(c, (ChestRun){.mine = mine, .outside = 1}, events, &lines, pool);
        CHECK(pool[0] == 6 && pool[1] == 6);
    }
    /* an event that ends and another that begins half a second later are one chain: the item came in the first */
    for (int mine = 0; mine < 2; mine++) {
        Lines lines;
        int64_t pool[2] = {-1, -1};
        chest_run(c, (ChestRun){.mine = mine, .chain = 1}, events, &lines, pool);
        CHECK(pool[0] == 4 && pool[1] == 4);
        CHECK(chest_ties(&lines, CHEST_A) == 1);
    }

    /* the room's set of a chest is not this player's opening: nothing is tied to it, whatever this game gained meanwhile (and the next turning on is its own again) */
    {
        CoopSync *e[2];
        ConsentLink l[2];
        chest_room(e, l);
        Lines lines;
        memset(&lines, 0, sizeof lines);
        coop_sync_trace(e[0], line_keep, &lines);
        G.eng = e[0];
        GFlag *b = must(CHEST_B);
        logat = 0, logbuf[0] = 0;
        ProgressWrite w = {.ctx = c, .mgr = mgr};
        const CoopApply set = {0, COOP_CAT_PROGRESS, CHEST_B, 1};
        st(events + 104, 1, 8), events_forget(), G.ev_start = G.ev_end = 0;
        now_ms += 100, events_hold(c, now_ms);
        CHECK(progress_write(&w, &set) == 1 && b->room_set);   /* the room gave it: set in the game's own ring */
        chest_pump(e, l, 1000);
        coop_sync_pool_local(e[0], COOP_CAT_KEYS, I_KEYS, 4, -1, now_ms);   /* a key from somewhere else in the same event */
        chest_pump(e, l, 1000);
        st(events + 104, 0, 8), st(b->addr + B_CURRENT, 1, 1);   /* the game's drain turns the flag on */
        scan_flag(c, mgr, b, now_ms), events_hold(c, now_ms);
        CHECK(!b->room_set && b->last == 1);
        CHECK(chest_ties(&lines, CHEST_B) == 0 && strstr(logbuf, "was opened here") == NULL);
        G.eng = NULL;
        coop_sync_free(e[0]), coop_sync_free(e[1]);
    }
    /* a chest flag with no event around it (a load that puts a set chest back is not a flip, a flag turning on outside any event) ties nothing */
    {
        CoopSync *e[2];
        ConsentLink l[2];
        chest_room(e, l);
        Lines lines;
        memset(&lines, 0, sizeof lines);
        coop_sync_trace(e[0], line_keep, &lines);
        G.eng = e[0];
        GFlag *cc = must(CHEST_C);
        logat = 0, logbuf[0] = 0;
        st(events + 104, 1, 8), events_forget(), G.ev_start = G.ev_end = 0;
        now_ms += 100, events_hold(c, now_ms);
        chest_pump(e, l, 1400);
        coop_sync_pool_local(e[0], COOP_CAT_KEYS, I_KEYS, 4, -1, now_ms);
        chest_pump(e, l, 500);
        st(events + 104, 0, 8), events_hold(c, now_ms);   /* the event ended */
        chest_pump(e, l, 1500);                            /* and a moment more than the window passes */
        st(cc->addr + B_CURRENT, 1, 1);
        scan_flag(c, mgr, cc, now_ms);
        CHECK(chest_ties(&lines, CHEST_C) == 0 && cc->last == 1);
        G.eng = NULL;
        coop_sync_free(e[0]), coop_sync_free(e[1]);
    }
    G.trace = 0;
    if (!failures) printf("PASS: a chest's gift: the host ties it to the chest flag its own player's game turned on (not the room's set, not a flag with no event around it), from the start of the event or chain, and a chest two games opened is one key in the pool\n");
}

/* a beaten boss: one set for each of the eight bosses (tests/oot_coop_boss_checks.h) */
#include "oot_coop_boss_checks.h"

/* a dungeon's 43 guard flags: held while this game is inside the dungeon that owns them (tests/oot_coop_guard_checks.h) */
#include "oot_coop_guard_checks.h"

/* ---- story scenes (host/coop_scenes.h): the played flags a game keeps its own unless the room shares them */
static int cmp_u32(const void *a, const void *b) { const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
static void set_scenes(const uint32_t *hashes, size_t n) {
    static uint32_t list[16];
    memcpy(list, hashes, n * sizeof *list);
    qsort(list, n, sizeof *list, cmp_u32);
    G.scenes_made = (CoopScenes){.hash = list, .n = n, .events = (uint32_t)n + 3, .gated = 3, .files = 10, .stamp = coop_scenes_stamp(list, n)};
}
static CoopSync *scene_engine(const CoopRules *rules) {
    CoopSync *e = coop_sync_new(4321, G.schema);
    const int ids[] = {1};
    const uint64_t sessions[] = {4321};
    uint8_t seed[32] = {7};
    coop_sync_seed(e, seed);
    coop_sync_name(e, "Scene test");
    coop_sync_room(e, "23456789BCDFGHJKMN", 1, ids, sessions, 1, 1, now_ms);
    coop_sync_settings(e, rules, 1);
    coop_sync_limits(e, limit_fn, NULL);
    return e;
}
/* A beaten boss's proof flags are never story scenes. Most of them are played-event flags (the death setting, the outro), which are on the list of scenes made from the game's
   own files, and the rule Story scenes: Per player (the default) tells none of those to the room and takes none: a proof that is never whole is a boss set that is never given.
   A proof flag is classified as shared progress (held for its set, boss_hold) whatever the list says; the control, a played-event flag on the list that is in no set, is a scene. */
static void check_boss_proof_is_not_a_scene(void) {
    const int before = failures;
    static uint32_t list[BT_ALL * BT_PROOF + 1];
    size_t n = 0;
    for (int i = 0; i < BT_ALL; i++)
        for (int k = 0; k < bt_n(boss_t[i].proof, BT_PROOF); k++) list[n++] = boss_t[i].proof[k].hash;
    const uint32_t control = 0x13572468u;   /* a played-event flag of no boss's set */
    list[n++] = control;
    qsort(list, n, sizeof *list, cmp_u32);
    const CoopScenes made = {.hash = list, .n = n, .events = (uint32_t)n + 3, .gated = 3, .files = 10, .stamp = coop_scenes_stamp(list, n)};
    Sets s;
    memset(&s, 0, sizeof s);
    s.scenes = &made;
    for (int i = 0; i < BT_ALL; i++) {
        const BossT *b = &boss_t[i];
        for (int k = 0; k < bt_n(b->proof, BT_PROOF); k++) {
            const Class cl = classify(0, b->proof[k].hash, 8, 0, b->proof[k].def, &s);
            CHECK_B(cl.cat == COOP_CAT_PROGRESS && !cl.scene, b);
        }
    }
    const Class ctl = classify(0, control, 8, 0, 0, &s);
    CHECK(ctl.cat == COOP_CAT_PROGRESS && ctl.scene == 1);
    if (failures == before) puts("PASS: a beaten boss's proof flags are shared progress even when the list of story scenes names them (Per player would keep every boss's set from being whole)");
}

/* ---- hints, tutorials and first talks: the markers of the game's four "seen it" structs (Navi's hint balloons, the action guide's "is new" and "is done" tutorial hints, the first talk to
   each NPC) are one saved Bool each. Shared like the rest, one player's hint or first talk marked it seen for the other, who then missed the hint or heard the second-time lines.
   They are each player's own like the story scenes (same rule, same hold), unless a file of the game names them (the second half of the list: a map icon, a person that moves, another hint
   reads one) or the game's code reads them (code_read_hints), which stay shared; and a story scene stays a story scene. */
static Class hint_class(uint32_t h, const uint32_t *members, size_t n, const CoopScenes *made) {
    Sets s;
    memset(&s, 0, sizeof s);
    s.hints.cap = 64, s.hints.h = calloc(64, sizeof *s.hints.h);
    for (size_t i = 0; i < n; i++) hset_add(&s.hints, members[i]);
    s.scenes = made;
    const Class k = classify(0, h, 8, 0, 0, &s);
    free(s.hints.h);
    return k;
}

static void check_hints(Ctx *c) {
    const int before = failures;
    const unsigned keep = st_count;
    const uint32_t talked[][2] = {{0x6001, plain[30]}, {0x6002, plain[31]}}, hint[][2] = {{0x6101, plain[32]}, {0x6102, plain[33]}};
    const uint32_t gnew[][2] = {{0x6201, plain[34]}}, gend[][2] = {{0x6301, plain[35]}};
    G.scenes_made = (CoopScenes){0};
    CHECK(build_table(c, mgr) == 1);
    const unsigned progress = G.count[COOP_CAT_PROGRESS];
    const uint32_t no_structs = G.schema;
    CHECK(G.nhint == 0 && !must(plain[30])->scene);   /* (the structs are not in the game's list yet: nothing is a hint) */
    add_struct(S_FIRST_TALK, talked, 2), add_struct(S_HINT_BALLOON, hint, 2), add_struct(S_GUIDE_NEW, gnew, 1), add_struct(S_GUIDE_END, gend, 1);

    /* nothing names a member: all six are hints, progress still (the room's progress mode governs them first), each player's own; a flag in none of the structs is as before */
    CHECK(build_table(c, mgr) == 1);
    CHECK(G.nhint == 6 && G.nscene == 0 && G.count[COOP_CAT_PROGRESS] == progress);
    for (int i = 30; i < 36; i++) {
        GFlag *f = must(plain[i]);
        CHECK(f && f->cat == COOP_CAT_PROGRESS && f->scene == SCENE_HINT && scene_held(f));
    }
    CHECK(!must(plain[29])->scene && !must(plain[36])->scene && !must(plain[0])->scene);
    CHECK(G.schema != no_structs);                                     /* a table with hints is another schema than one without (games of one head with the other do not merge) */
    const uint32_t hint_schema = G.schema;
    CHECK(build_table(c, mgr) == 1 && G.schema == hint_schema);

    /* a file of the game names a member (a placement, a flow, a logic graph, a hint's own condition reads it): shared, whatever the rule says */
    const uint32_t named_one[] = {plain[31]}, named_two[] = {plain[31], plain[33]};
    G.scenes_made = (CoopScenes){.named = (uint32_t *)named_one, .nnamed = 1};
    CHECK(build_table(c, mgr) == 1);
    CHECK(G.nhint == 5 && !must(plain[31])->scene && must(plain[31])->cat == COOP_CAT_PROGRESS && must(plain[30])->scene == SCENE_HINT && must(plain[35])->scene == SCENE_HINT);
    CHECK(!scene_held(must(plain[31])) && G.schema != hint_schema);
    G.scenes_made = (CoopScenes){.named = (uint32_t *)named_two, .nnamed = 2};
    CHECK(build_table(c, mgr) == 1 && G.nhint == 4 && !must(plain[33])->scene);
    G.scenes_made = (CoopScenes){.named = (uint32_t *)named_one, .nnamed = 1};
    const uint32_t named_schema = (build_table(c, mgr), G.schema);
    G.scenes_made = (CoopScenes){.named = (uint32_t *)named_two, .nnamed = 2};
    CHECK(build_table(c, mgr) == 1 && G.schema != named_schema);        /* another list of names: a schema of its own */

    /* a member that is also a story scene is a story scene: counted there, not twice */
    {
        const uint32_t on_list[] = {plain[32]};
        set_scenes(on_list, 1);
        G.scenes_made.named = (uint32_t *)named_one, G.scenes_made.nnamed = 1;
        CHECK(build_table(c, mgr) == 1 && G.nscene == 1 && G.nhint == 4 && must(plain[32])->scene == SCENE_STORY && must(plain[30])->scene == SCENE_HINT);
    }

    /* what the game's own code reads stays shared whatever the list says (a short list of numbers: no file holds those reads), each entry once */
    {
        const CoopScenes empty = {0};
        const uint32_t other = 0x12345678u;
        CHECK(sizeof code_read_hints / sizeof *code_read_hints == 8);   /* (one first talk the code reads, seven special lines a BoolExp program or the code reads) */
        for (size_t i = 0; i < sizeof code_read_hints / sizeof *code_read_hints; i++) {
            const uint32_t both[] = {code_read_hints[i], other};
            CHECK(hint_class(code_read_hints[i], both, 2, &empty).cat == COOP_CAT_PROGRESS && hint_class(code_read_hints[i], both, 2, &empty).scene == 0);
            CHECK(hint_class(other, both, 2, &empty).scene == SCENE_HINT);
            for (size_t j = 0; j < i; j++) CHECK(code_read_hints[i] != code_read_hints[j]);
        }
        const uint32_t member[] = {other};
        CHECK(hint_class(other, member, 1, &empty).scene == SCENE_HINT && hint_class(other, member, 1, NULL).scene == SCENE_HINT);   /* (no list at all: the same) */
        CHECK(hint_class(other + 1, member, 1, &empty).scene == 0);                                                                  /* in none of the structs: shared */
        CHECK(hint_class(other, member, 1, &empty).cat == COOP_CAT_PROGRESS);
    }
    /* the four structs the table is made from, by hash, once each and with names that fit the scan's bound */
    CHECK(sizeof seen_kinds / sizeof *seen_kinds == 5);
    CHECK(seen_kinds[0].hash == S_HINT_BALLOON && seen_kinds[1].hash == S_GUIDE_NEW && seen_kinds[2].hash == S_GUIDE_END && seen_kinds[3].hash == S_FIRST_TALK &&
          seen_kinds[4].hash == S_SPECIAL_TALK);
    /* only the special lines (a person's own flow sets and asks them by name) let the flow that names a member alone be its own reader */
    CHECK(!seen_kinds[0].own_flow && !seen_kinds[1].own_flow && !seen_kinds[2].own_flow && !seen_kinds[3].own_flow && seen_kinds[4].own_flow);
    for (size_t i = 0; i < sizeof seen_kinds / sizeof *seen_kinds; i++) {
        CHECK(seen_kinds[i].hash && seen_kinds[i].length >= 1 && seen_kinds[i].length <= COOP_SCENES_NAME_MAX);
        for (size_t j = 0; j < i; j++) CHECK(seen_kinds[i].hash != seen_kinds[j].hash);
    }

    /* the rule decides, as for scenes: held (neither told nor taken) unless the room shares them; the count line says how many */
    G.scenes_made = (CoopScenes){.named = (uint32_t *)named_one, .nnamed = 1};
    CHECK(build_table(c, mgr) == 1);
    {
        GFlag *h30 = must(plain[30]), *h31 = must(plain[31]);
        G.scenes_shared = 0;
        CHECK(scene_held(h30) && !scene_held(h31));
        G.scenes_shared = 1;
        CHECK(!scene_held(h30) && !scene_held(h31));
        G.scenes_shared = 0;
        int32_t v = -7;
        CoopApply a = {0, COOP_CAT_PROGRESS, plain[30], 1};
        CHECK(!apply_value(h30, &a, 0, &v));                              /* a value that arrives for a hint is not taken */
        a.hash = plain[31];
        CHECK(apply_value(h31, &a, 0, &v) && v == 1);                      /* one something reads is */
        G.scenes_shared = 1;
        a.hash = plain[30];
        CHECK(apply_value(h30, &a, 0, &v) && v == 1);
        G.scenes_shared = 0;
        logat = 0, logbuf[0] = 0;
        say_counts("playing a save");
        CHECK(strstr(logbuf, "hints, tutorials and first talks") && strstr(logbuf, "story scenes and 5 of them hints"));
    }
    {   /* told to the engine: one player's hint stays in his game, a marker something reads goes to the room */
        CoopRules rules;
        coop_rules_default(&rules);
        G.eng = scene_engine(&rules);
        CHECK(G.eng != NULL);
        if (G.eng) {
            G.scenes_shared = 0, G.mgr = 0, G.bound = 0, G.checked = 0, G.refused = 0;
            st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[30]) + B_CURRENT, 1, 1);   /* a hint shown here */
            st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[34]) + B_CURRENT, 1, 1);   /* a tutorial shown here */
            st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[31]) + B_CURRENT, 1, 1);   /* and a marker something reads */
            bind_tables(c, mgr);
            CHECK(G.bound);
            CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[30]) == 0 && coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[34]) == 0);   /* not told */
            CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[31]) == 1);                                                                /* told: something reads it */
            G.scenes_shared = 1;                                                    /* the maker shares scenes: told at the next look */
            scan_flag(c, mgr, must(plain[30]), now_ms), scan_flag(c, mgr, must(plain[34]), now_ms);
            CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[30]) == 1 && coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[34]) == 1);
            coop_sync_free(G.eng);
            G.eng = NULL;
        }
        for (int i = 0; i < NB; i++) st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[i]) + B_CURRENT, i & 1, 1);
        G.scenes_shared = 0, G.mgr = 0, G.bound = 0, G.checked = 0;
    }

    {   /* the special lines: the fifth struct is read like the others (what a file names stays shared, as for the rest; the flow that names one alone is the scene module's) */
        const uint32_t special[][2] = {{0x6401, plain[36]}, {0x6402, plain[37]}};
        add_struct(S_SPECIAL_TALK, special, 2);
        const uint32_t named_special[] = {plain[37]};
        G.scenes_made = (CoopScenes){0};
        CHECK(build_table(c, mgr) == 1 && G.nhint == 8 && must(plain[36])->scene == SCENE_HINT && must(plain[37])->scene == SCENE_HINT);
        G.scenes_made = (CoopScenes){.named = (uint32_t *)named_special, .nnamed = 1};
        CHECK(build_table(c, mgr) == 1 && G.nhint == 7 && must(plain[36])->scene == SCENE_HINT && !must(plain[37])->scene);
    }

    /* put the database back: the structs gone from the list, the table as before */
    st_count = keep, st(mgr + 0xc10, keep, 4);
    G.scenes_made = (CoopScenes){0};
    CHECK(build_table(c, mgr) == 1 && G.nhint == 0 && G.schema == no_structs && G.count[COOP_CAT_PROGRESS] == progress);
    if (failures == before) puts("PASS: hints, tutorials and first talks (the markers of the four \"seen it\" structs) are each player's own like the story scenes, held and applied by the same rule; one a file of the game names or its code reads stays shared; a story scene stays a story scene; the schema follows");
}

static void check_scenes(Ctx *c) {
    /* the table: three plain progress flags are on the list; a flag the table has no entry for, a song and a first-get marker are
       there too, and none of those is a scene (the classification decides what a flag is; the list only says which progress flags are scenes) */
    const uint32_t on_list[] = {plain[7], plain[8], plain[20], B_TEMP, song_flags[3], B_FIRSTGET};
    G.scenes_made = (CoopScenes){0};
    CHECK(build_table(c, mgr) == 1);
    const unsigned progress = G.count[COOP_CAT_PROGRESS], songs = G.count[COOP_CAT_SONGS], items = G.count[COOP_CAT_ITEMS];
    const uint32_t plain_schema = G.schema;
    CHECK(G.nscene == 0 && must(plain[7]) && !must(plain[7])->scene);
    set_scenes(on_list, sizeof on_list / sizeof *on_list);
    CHECK(build_table(c, mgr) == 1);
    CHECK(G.nscene == 3 && must(plain[7])->scene && must(plain[8])->scene && must(plain[20])->scene && !must(plain[9])->scene);
    CHECK(!must(song_flags[3])->scene && !must(B_FIRSTGET)->scene && !flag_by_hash(B_TEMP));
    CHECK(must(plain[7])->cat == COOP_CAT_PROGRESS);   /* still progress: the room's progress mode governs them first */
    CHECK(G.count[COOP_CAT_PROGRESS] == progress && G.count[COOP_CAT_SONGS] == songs && G.count[COOP_CAT_ITEMS] == items);
    CHECK(G.schema != plain_schema);
    const uint32_t scene_schema = G.schema;
    CHECK(build_table(c, mgr) == 1 && G.schema == scene_schema);   /* the same table and list, the same schema */
    const uint32_t other_list[] = {plain[7], plain[8], plain[21]};
    set_scenes(other_list, 3);
    CHECK(build_table(c, mgr) == 1 && G.schema != scene_schema && G.schema != plain_schema);   /* another list: a schema of its own */
    set_scenes(on_list, sizeof on_list / sizeof *on_list);
    CHECK(build_table(c, mgr) == 1 && G.schema == scene_schema);

    /* held: a scene flag is this game's own unless the room's rule shares it; nothing else is ever held */
    GFlag *f7 = must(plain[7]), *f8 = must(plain[8]), *f3 = must(plain[3]);
    G.scenes_shared = 0;
    CHECK(scene_held(f7) && scene_held(f8) && !scene_held(f3));
    G.scenes_shared = 1;
    CHECK(!scene_held(f7) && !scene_held(f8) && !scene_held(f3));
    G.scenes_shared = 0;

    /* what the game's own code reads (a short list of numbers: the code names these flags by their hashes, which no file of the game's data
       holds) stays shared whatever the list says: it is a scene's flag that something else depends on, as the names in the data are */
    {
        Sets s = {.scenes = &G.scenes_made};
        uint32_t other = 0x12345678u;
        CHECK(sizeof code_read_scenes / sizeof *code_read_scenes == 18);
        for (size_t i = 0; i < sizeof code_read_scenes / sizeof *code_read_scenes; i++) {
            const uint32_t both[] = {code_read_scenes[i], other};
            set_scenes(both, 2);
            CHECK(classify(0, code_read_scenes[i], 8, 0, 0, &s).cat == COOP_CAT_PROGRESS && !classify(0, code_read_scenes[i], 8, 0, 0, &s).scene);
            CHECK(classify(0, other, 8, 0, 0, &s).scene == 1);
            for (size_t j = 0; j < i; j++) CHECK(code_read_scenes[i] != code_read_scenes[j]);
        }
        set_scenes(on_list, sizeof on_list / sizeof *on_list);
    }

    /* what is applied: a scene flag only when the room shares scenes; a flag of any other kind as before */
    {
        int32_t v = -7;
        CoopApply a = {0, COOP_CAT_PROGRESS, plain[8], 1};   /* (plain[8] reads 0 here: an unplayed scene) */
        CHECK(!apply_value(f8, &a, 0, &v));
        a.hash = plain[2];
        CHECK(!f3->scene && apply_value(must(plain[2]), &a, 0, &v) && v == 1);
        G.scenes_shared = 1;
        a.hash = plain[8];
        CHECK(apply_value(f8, &a, 0, &v) && v == 1);
        G.scenes_shared = 0;
    }

    /* what is told to the engine: at the bind and by the scan, only what the room shares */
    CoopRules rules;
    coop_rules_default(&rules);
    G.eng = scene_engine(&rules);
    CHECK(G.eng != NULL);
    if (!G.eng) return;
    G.scenes_shared = 0, G.mgr = 0, G.bound = 0, G.checked = 0, G.refused = 0;
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[7]) + B_CURRENT, 1, 1);   /* a scene played here */
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[8]) + B_CURRENT, 0, 1);
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[3]) + B_CURRENT, 1, 1);   /* and a flag that is not a scene */
    bind_tables(c, mgr);
    CHECK(G.bound);
    CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[3]) == 1);         /* told */
    CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[7]) == 0);         /* this player's own: not told */
    CHECK(must(plain[7])->last == SCENE_UNSEEN && must(plain[3])->last == 1);
    scan_flag(c, mgr, must(plain[7]), now_ms), scan_flag(c, mgr, must(plain[3]), now_ms);
    CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[7]) == 0 && must(plain[7])->last == SCENE_UNSEEN);
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[8]) + B_CURRENT, 1, 1);  /* another scene played: still its own */
    scan_flag(c, mgr, must(plain[8]), now_ms);
    CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[8]) == 0);
    G.scenes_shared = 1;                                                   /* the maker changes the rule: shared from now on */
    scan_flag(c, mgr, must(plain[7]), now_ms), scan_flag(c, mgr, must(plain[8]), now_ms), scan_flag(c, mgr, must(plain[9]), now_ms);
    CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[7]) == 1 && coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[8]) == 1);   /* both told at once */
    CHECK(must(plain[7])->last == 1 && coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[20]) == 0);
    G.scenes_shared = 0;                                                   /* and back: what was merged stays, nothing more is told */
    scan_flag(c, mgr, must(plain[7]), now_ms);
    CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[7]) == 1 && must(plain[7])->last == SCENE_UNSEEN);
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[20]) + B_CURRENT, 1, 1);
    scan_flag(c, mgr, must(plain[20]), now_ms);
    CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[20]) == 0);
    G.scenes_shared = 1;
    scan_flag(c, mgr, must(plain[20]), now_ms);
    CHECK(coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[20]) == 1);
    coop_sync_free(G.eng);

    /* a bind under a rule that shares: told at once */
    G.eng = scene_engine(&rules);
    G.scenes_shared = 1, G.mgr = 0, G.bound = 0, G.checked = 0;
    bind_tables(c, mgr);
    CHECK(G.bound && coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[7]) == 1 && coop_sync_flag(G.eng, COOP_CAT_PROGRESS, plain[3]) == 1);
    CHECK(strstr(logbuf, "story scene"));   /* the counts line says how many progress flags are scenes */
    coop_sync_free(G.eng);
    G.eng = NULL;
    for (int i = 0; i < NB; i++) st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[i]) + B_CURRENT, i & 1, 1);   /* (the values the database was made with) */

    /* the list is made on a thread of its own: bound only once it is ready; a list that cannot be made shares nothing and says so, once */
    G.eng = scene_engine(&rules);
    G.scenes_shared = 0, G.mgr = 0, G.bound = 0, G.checked = 0, G.scenes_said = 0;
    scenes_answer = 0, scenes_asked = 0, logat = 0, logbuf[0] = 0;
    bind_tables(c, mgr);
    CHECK(!G.bound && scenes_asked == 1 && !strstr(logbuf, "story scene"));   /* still being made: nothing bound, nothing said */
    scenes_answer = -1;
    bind_tables(c, mgr), bind_tables(c, mgr);
    CHECK(!G.bound && strstr(logbuf, "story scenes") && strstr(logbuf, "shares nothing"));
    {
        const char *first = strstr(logbuf, "shares nothing");
        CHECK(first && !strstr(first + 1, "shares nothing"));   /* said once */
    }
    scenes_answer = 1;
    bind_tables(c, mgr);
    CHECK(G.bound);
    coop_sync_free(G.eng);
    G.eng = NULL, G.bound = 0;

    /* the room's rule: the maker's signed value, read from the offer; absent, or anything but 1, is each player's own */
    CoopRules r;
    coop_rules_default(&r);
    CHECK(!scenes_rule(&r));                                              /* the default: each player */
    CHECK(coop_feature_set(&r, COOP_RULE_SCENES, 1) && scenes_rule(&r));
    CHECK(coop_feature_set(&r, COOP_RULE_SCENES, 0) && !scenes_rule(&r));
    memset(&r, 0, sizeof r);
    CHECK(!scenes_rule(&r) && !scenes_rule(NULL));                        /* no rules at all */
    for (int shared = 0; shared < 2; shared++) {
        CoopSync *one = coop_sync_new(1, 77), *two = coop_sync_new(2, 77);
        uint8_t seed[32] = {1};
        coop_sync_seed(one, seed);
        seed[0] = 2, coop_sync_seed(two, seed);
        coop_sync_name(one, "One"), coop_sync_name(two, "Two");
        const int ids[] = {1, 2};
        const uint64_t sessions[] = {101, 202};
        CoopRules maker;
        coop_rules_default(&maker);
        CHECK(coop_feature_set(&maker, COOP_RULE_SCENES, shared));
        coop_sync_settings(one, &maker, 1), coop_sync_settings(two, &r, 0);
        coop_sync_room(one, "CONSENT", 1, ids, sessions, 2, 1, now_ms);
        coop_sync_room(two, "CONSENT", 2, ids, sessions, 2, 1, now_ms);
        ConsentLink to_one = {one, 2}, to_two = {two, 1};
        current_view = (CoopView){.state = COOP_JOINED, .self = 1, .session = 101, .n = 2, .member = {{.id = 1, .session = 101}, {.id = 2, .session = 202}}};
        G.view = current_view;
        G.scenes_shared = !shared, G.scenes_said = 0;
        for (int i = 0; i < 60; i++) {
            now_ms += 100;
            coop_sync_tick(one, now_ms, consent_send, &to_two);
            coop_sync_tick(two, now_ms, consent_send, &to_one);
        }
        for (int who = 0; who < 2; who++) {   /* the maker's game, then the joiner's: the rule comes in the maker's signed charter */
            G.eng = who ? two : one;
            G.scenes_shared = !shared, logat = 0, logbuf[0] = 0;
            offer_update(now_ms);
            CHECK(G.scenes_shared == shared);
            CHECK(strstr(logbuf, "story scenes") != NULL);   /* a change of the rule is said */
            logat = 0, logbuf[0] = 0;
            offer_update(now_ms);
            CHECK(G.scenes_shared == shared && !strstr(logbuf, "story scenes"));   /* and only the change */
        }
        G.eng = NULL;
        coop_sync_free(one), coop_sync_free(two);
    }
    G.scenes_shared = 0;
    G.scenes_made = (CoopScenes){0};
    CHECK(build_table(c, mgr) == 1 && G.schema == plain_schema && G.nscene == 0);   /* no list, the schema of before */
    printf("PASS: story scenes: classified, held, applied and told to the engine by the room's rule; the list is awaited; the rule is read from the offer\n");
}

/* what a game that skipped a scene gets from the room and what it does not (tests/oot_coop_skip_checks.h) */
#include "oot_coop_skip_checks.h"

/* why a closed gate is closed, as the present tells the shared world (tests/oot_coop_reason_checks.h) */
#include "oot_coop_reason_checks.h"

/* The ticket calls under the gameplay lock (host/oot_coop.c): the plain one reads a lock that is busy this moment as no ticket (0), which is right for a caller that asks
   once a frame and wants the ticket; the _try one says -1 for it (no answer: nothing was asked, nothing is known, and it is no revocation), and 1 or 0 only when it asked.
   The shared world's decision reads the second: the seventh hold (h7) showed a world that waited and ran again about every 15 s because a busy lock was taken for a
   capability that was gone. */
static void check_ticket_try(void) {
#ifdef OOT_TICKET_TRY_MISSING   /* (a source before the call: the check fails, the fixture still builds) */
    CHECK(0 && "host/oot_coop.c has no hos_oot_coop_gameplay_ticket_try");
#else
    const CoopGameplay saved = G.gameplay;   /* (what the checks after this one are given: left as it was) */
    G.gameplay = (CoopGameplay){0};
    const CoopGameplayWriter world = {COOP_GAMEPLAY_VERSION, sizeof world, COOP_GAMEPLAY_WORLD, COOP_GAMEPLAY_DURABLE, sizeof(int), body_ok};
    CHECK(coop_gameplay_register(&G.gameplay, &world));
    CoopGameplayContext context = {0};
    context.version = COOP_GAMEPLAY_VERSION, context.size = sizeof context, context.capabilities = COOP_GAMEPLAY_DURABLE;
    context.offer = 9, context.rules_epoch = 3, context.terms = 7, context.room_session = 101, context.save_generation = 1, context.area_generation = 1;
    context.accepted_session[2] = 202;
    coop_gameplay_publish(&G.gameplay, &context);
    lock_held = 0;
    CoopGameplayTicket mine, theirs, plain, other, none;
    /* asked: the room's own ticket (the room's session) and an accepted member's (its session) */
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, &mine) == 1 && mine.slot == COOP_GAMEPLAY_WORLD && mine.member == 0 && mine.session == 101 && ticket_works(&mine));
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 2, &theirs) == 1 && theirs.member == 2 && theirs.session == 202 && ticket_works(&theirs));
    CHECK(hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, 0, &plain) == 1 && !memcmp(&plain, &mine, sizeof plain));   /* (the plain call gives the same ticket) */
    /* asked and not available is a real answer: a member nobody accepted, an id that is no member, a slot with no writer */
    memset(&none, 0x5a, sizeof none);
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 3, &none) == 0 && !ticket_works(&none));
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, COOP_GAMEPLAY_MEMBERS + 1, &none) == 0);
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_PROGRESS, 0, &none) == 0);
    /* the lock is busy: -1 whatever the answer would have been, and the ticket is left alone; the plain call says 0 */
    lock_held = 1;
    memset(&other, 0x5a, sizeof other);
    memcpy(&none, &other, sizeof none);
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, &other) == -1 && !memcmp(&other, &none, sizeof other));
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 2, &other) == -1 && !memcmp(&other, &none, sizeof other));
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 3, &other) == -1 && hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_PROGRESS, 0, &other) == -1);
    CHECK(hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, 0, &other) == 0 && hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, 2, &other) == 0);
    lock_held = 0;
    CHECK(ticket_works(&mine) && ticket_works(&theirs));   /* (a ticket given before is as good as it was: a busy lock changed nothing) */
    /* the capability really gone (the context closed): 0 for each, and a busy lock is still no answer */
    coop_gameplay_publish(&G.gameplay, &(CoopGameplayContext){0});
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, &none) == 0 && hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 2, &none) == 0);
    CHECK(!ticket_works(&mine) && !ticket_works(&theirs));
    lock_held = 1;
    CHECK(hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, &none) == -1);
    lock_held = 0;
    G.gameplay = saved;
#endif
}

int main(int argc, char **argv) {
    if (argc == 2) {
        check_accept_log(!strcmp(argv[1], "accept-log-pvp") ? COOP_ROOM_PVP_SETUP : COOP_ROOM_COOP);
        return failures ? 1 : 0;
    }
    for (int i = 0; i < 2; i++) regions[i].mem = calloc(1, regions[i].size);
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[31] = 0x10f00000ull;
    check_per_game_flags(&c);

    /* ---- the classification of a made-up table */
    make_database();
    add(0, B_TEMP, 8 | 1, 0, 0, 0);       /* reverts at a scene change */
    add(0, B_DAY, 16 | 2, 0, 0, 0);       /* at a new day */
    add(0, B_OPTION, 4 | 8, 0, 0, 0);     /* an option */
    add(0, B_FILE1, 8, 1, 0, 0);          /* another save file */
    add(0, B_NOFILE, 8, -1, 0, 0);        /* not saved */
    add(0, B_NORESET, 0, 0, 0, 0);        /* never reset by a new game */
    add(0, B_INV, 32, 0, 1, 1);           /* starts true */
    add(0, B_FIRSTGET, 16, 0, 0, 0);
    add(0, B_COLLIDE, 8, 0, 0, 1);        /* the same slot as B_FIRSTGET: found by probing */
    add(0, song_flags[3], 8, 0, 0, 0);
    add(0, heart_reward_flags[2], 8, 0, 0, 0);
    for (size_t i = 0; i < sizeof boss_area / sizeof *boss_area; i++) add(0, boss_area[i], 8, 0, 0, 0);   /* saved, reset by a new game: the boss fights' */
    /* what one player's own game owns: Link's age, Sequence_IsChildhood, a saved Bool that STARTS true (reset 8, file 0), so an adult
       is "changed from its default": shared, it made every child player adult at the accept (B's log of reports/BandwidthUx-files/
       sessions/bw-after-burst-apart: "applied progress cea220d3 = 0", the map still KokiriForest_Child) */
    for (size_t i = 0; i < sizeof own_state / sizeof *own_state; i++) add(0, own_state[i], 8, 0, 1, 1);
    /* flags the game's own logic sets AND clears (daurosk's list of five, the group PG_BOTH: all saved Bools that start false, reset 8,
       file 0): the Malon flags of the market and the castle, the Kokiri guards of the forest and the Lost Woods, the forest exit's Kokiri.
       Shared by "changed from the default", a 1 once raised in one game stays in the room and comes back to a game that cleared it
       itself at its next load (the register is dropped and filled again from the room) */
    for (size_t i = 0; i < PER_GAME_N; i++)
        if (per_game[i].group == PG_BOTH) add(0, per_game[i].hash, 8, 0, 0, 0);
    add(0, F_LOADING, 1, -1, 0, 0);
    for (int i = 0; i < 4; i++) add(0, transition_flags[i], 1, -1, 0, 0);
    const uint64_t e_pouch = add(1, I_POUCH, 8, 0, 0, 3);
    add(1, I_OTHER, 8, 0, 0, 7);
    add(1, I_KEYS, 8, 0, 0, 2);
    add(1, I_DUNGEON_OTHER, 8, 0, 0, 1);
    const uint64_t e_wallet = add(1, I_WALLET, 8, 0, 0, 200);
    const uint64_t e_capseeds = add(1, I_CAP_SEEDS, 8, 0, 0, 40);
    add(1, I_CAP_OTHER, 8, 0, 0, 1);
    add(1, I_UNRELATED, 8, 0, 0, 5);
    add(1, I_LENS, 8, 0, 0, 1);
    add(1, F_RUPEES, 8, 0, 0, 99);
    add(1, F_MAGIC_SIZE, 8, 0, 0, 1);
    add(1, quest_counts[0], 8, 0, 0, 1);
    add(1, own_counts[5], 8, 0, 0, 1);
    add(1, ammo[0].count, 8, 0, 0, 20);
    add(1, ammo[1].count, 8, 0, 0, 5);
    const uint64_t e_clock = add(2, F_PLAY_CLOCK, 8, 0, 0, 0);
    {
        const uint32_t first_get[][2] = {{0x5001, B_FIRSTGET}};
        const uint32_t pouch[][2] = {{0x5101, P_ITEM}, {0x5102, P_QUEST}, {0x5103, P_OWN}, {0x5104, P_AMMO0}, {0x5105, P_AMMO1},
                                     {0x5106, P_LENS}};
        const uint32_t item[][2] = {{M_STOCK, I_POUCH}, {0x5201, I_OTHER}};
        const uint32_t quest[][2] = {{M_STOCK, quest_counts[0]}}, own[][2] = {{M_STOCK, own_counts[5]}}, lens[][2] = {{M_STOCK, I_LENS}};
        const uint32_t am0[][2] = {{M_STOCK, ammo[0].count}}, am1[][2] = {{M_STOCK, ammo[1].count}};
        const uint32_t dungeon[][2] = {{0x5301, D_FOREST}}, forest[][2] = {{M_SMALL_KEYS, I_KEYS}, {0x5302, I_DUNGEON_OTHER}};
        const uint32_t capacity[][2] = {{CAP_RUPEES, I_WALLET}, {ammo[0].cap_member, I_CAP_SEEDS}, {0x5401, I_CAP_OTHER}};
        add_struct(S_FIRST_GET, first_get, 1), add_struct(S_POUCH, pouch, 6), add_struct(P_ITEM, item, 2);
        add_struct(P_QUEST, quest, 1), add_struct(P_OWN, own, 1), add_struct(P_AMMO0, am0, 1), add_struct(P_AMMO1, am1, 1);
        add_struct(P_LENS, lens, 1);
        add_struct(S_DUNGEON, dungeon, 1), add_struct(D_FOREST, forest, 2), add_struct(S_CAPACITY, capacity, 3);
    }
    CHECK(build_table(&c, mgr) == 1);
    CHECK(G.count[COOP_CAT_PROGRESS] == NB + 2);   /* the plain ones, B_INV and B_COLLIDE */
    CHECK(G.count[COOP_CAT_SONGS] == 1);
    CHECK(G.count[COOP_CAT_ITEMS] == 7);           /* B_FIRSTGET, I_POUCH, I_LENS, I_WALLET, I_CAP_SEEDS, I_CAP_OTHER, F_MAGIC_SIZE */
    CHECK(G.count[COOP_CAT_QUEST] == 1 && G.count[COOP_CAT_KEYS] == 1 && G.count[COOP_CAT_RUPEES] == 1 && G.count[COOP_CAT_AMMO] == 2);
    static const uint32_t left_out[] = {B_TEMP, B_DAY, B_OPTION, B_FILE1, B_NOFILE, B_NORESET, F_LOADING, I_OTHER,
                                        I_DUNGEON_OTHER, I_UNRELATED, F_PLAY_CLOCK};
    for (size_t i = 0; i < sizeof left_out / sizeof *left_out; i++) CHECK(!flag_by_hash(left_out[i]));
    CHECK(!flag_by_hash(heart_reward_flags[2]) && !flag_by_hash(own_counts[5]) && !flag_by_hash(transition_flags[0]));
    for (size_t i = 0; i < sizeof boss_area / sizeof *boss_area; i++)   /* where one player stands in a boss fight: not what the group has done */
        CHECK(!flag_by_hash(boss_area[i]));
    for (size_t i = 0; i < sizeof own_state / sizeof *own_state; i++)   /* what a player's own game owns: his age is not the group's */
        CHECK(!flag_by_hash(own_state[i]));
    for (size_t i = 0; i < PER_GAME_N; i++)   /* what the game sets and clears itself is not progress */
        if (per_game[i].group == PG_BOTH) CHECK(!flag_by_hash(per_game[i].hash));
    GFlag *f;
    if ((f = must(plain[0]))) CHECK(f->cat == COOP_CAT_PROGRESS && !f->is_int && f->max == 1 && !f->inv);
    if ((f = must(B_INV))) CHECK(f->cat == COOP_CAT_PROGRESS && f->inv && reg_of(f, 1) == 0 && reg_of(f, 0) == 1);
    if ((f = must(B_FIRSTGET))) CHECK(f->cat == COOP_CAT_ITEMS && !f->is_int);
    if ((f = must(B_COLLIDE))) CHECK(f->cat == COOP_CAT_PROGRESS && raw_of(&c, f) == 1);
    if ((f = must(song_flags[3]))) CHECK(f->cat == COOP_CAT_SONGS);
    if ((f = must(I_POUCH))) CHECK(f->cat == COOP_CAT_ITEMS && f->is_int && f->max == INT_MAX_ITEM && f->addr == e_pouch && raw_of(&c, f) == 3);
    if ((f = must(I_LENS))) CHECK(f->cat == COOP_CAT_ITEMS && f->is_int && f->max == INT_MAX_ITEM && raw_of(&c, f) == 1);
    if ((f = must(quest_counts[0]))) CHECK(f->cat == COOP_CAT_QUEST);
    if ((f = must(I_KEYS))) CHECK(f->cat == COOP_CAT_KEYS && f->max == KEY_MAX && f->cap_addr == 0);
    if ((f = must(F_RUPEES))) CHECK(f->cat == COOP_CAT_RUPEES && f->cap_addr == e_wallet);
    if ((f = must(ammo[0].count))) CHECK(f->cat == COOP_CAT_AMMO && f->cap_addr == e_capseeds);
    if ((f = must(ammo[1].count))) CHECK(f->cat == COOP_CAT_AMMO && f->cap_addr == 0);
    if ((f = must(I_CAP_OTHER))) CHECK(f->cat == COOP_CAT_ITEMS);
    if ((f = must(F_MAGIC_SIZE))) CHECK(f->cat == COOP_CAT_ITEMS);
    CHECK(G.npools == 4);
    for (int i = 0; i < G.nflags; i++) CHECK(coop_cat_is_pool(G.flags[i].cat) == (i >= G.nflags - G.npools));
    CHECK(entry_of(&c, mgr, C_BOOL, BOOL_SIZE, B_COLLIDE) && entry_of(&c, mgr, C_BOOL, BOOL_SIZE, B_FIRSTGET) &&
          entry_of(&c, mgr, C_BOOL, BOOL_SIZE, B_COLLIDE) != entry_of(&c, mgr, C_BOOL, BOOL_SIZE, B_FIRSTGET));
    CHECK(!entry_of(&c, mgr, C_BOOL, BOOL_SIZE, 0x7777777u) && !entry_of(&c, mgr, C_BOOL, BOOL_SIZE, 0));
    CHECK(entry_of(&c, mgr, C_UINT, INT_SIZE, F_PLAY_CLOCK) == e_clock);
    /* the engine's limits: a flag of the table in its own category, nothing else */
    CHECK(limit_fn(COOP_CAT_PROGRESS, plain[0], NULL) == 1 && limit_fn(COOP_CAT_ITEMS, plain[0], NULL) == 0);
    CHECK(limit_fn(COOP_CAT_KEYS, I_KEYS, NULL) == KEY_MAX && limit_fn(COOP_CAT_PROGRESS, B_TEMP, NULL) == 0);
    CHECK(limit_fn(COOP_CAT_ITEMS, I_POUCH, NULL) == INT_MAX_ITEM && limit_fn(COOP_CAT_ITEMS, 0x12345u, NULL) == 0);

    /* the schema: the same table, the same schema; a flag classified otherwise, another */
    const uint32_t schema = G.schema;
    CHECK(schema != 0 && build_table(&c, mgr) == 1 && G.schema == schema);
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[5]) + E_RESET, 8 | 256, 4);
    CHECK(build_table(&c, mgr) == 1 && G.schema != schema && !flag_by_hash(plain[5]) && G.count[COOP_CAT_PROGRESS] == NB + 1);
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[5]) + E_RESET, 8, 4);
    CHECK(build_table(&c, mgr) == 1 && G.schema == schema);

    check_scenes(&c);
    CHECK(build_table(&c, mgr) == 1);
    check_hints(&c);
    CHECK(build_table(&c, mgr) == 1);

    /* a damaged table: an entry index past the entries is skipped, a container past the guest is not read */
    {
        const uint32_t bogus = 0x7abcdef1u;
        table_put(kinds[0].table, kinds[0].cap, bogus, 9999);
        CHECK(build_table(&c, mgr) == 1 && !flag_by_hash(bogus) && !entry_of(&c, mgr, C_BOOL, BOOL_SIZE, bogus));
        const uint64_t keep = ld(mgr + C_INT + CN_ENTRIES, 8);
        st(mgr + C_INT + CN_ENTRIES, 0x7ffffff000ull, 8);
        const unsigned before = stray;
        CHECK(build_table(&c, mgr) == 1 && G.count[COOP_CAT_ITEMS] == 1 && !flag_by_hash(I_POUCH) && stray == before);
        st(mgr + C_INT + CN_ENTRIES, keep, 8);
        CHECK(build_table(&c, mgr) == 1 && G.count[COOP_CAT_ITEMS] == 7);
    }

    /* ---- what is applied: raised only, within the game's table */
    {
        GFlag *b = must(plain[0]), *inv = must(B_INV), *item = must(I_POUCH), *keys = must(I_KEYS), *rup = must(F_RUPEES);
        int32_t v = -7;
        CoopApply a = {0, COOP_CAT_PROGRESS, plain[0], 1};
        CHECK(apply_value(b, &a, 0, &v) && v == 1);
        CHECK(!apply_value(b, &a, 1, &v));                        /* already set */
        a.value = 2;
        CHECK(!apply_value(b, &a, 0, &v));                        /* a Bool is 1 or nothing */
        a.value = 0;
        CHECK(!apply_value(b, &a, 1, &v));                        /* never lowered */
        a.value = 1, a.cat = COOP_CAT_ITEMS;
        CHECK(!apply_value(b, &a, 0, &v));                        /* classified otherwise here */
        a.cat = COOP_CAT_PROGRESS, a.pool = 1;
        CHECK(!apply_value(b, &a, 0, &v));                        /* not a pool counter */
        CoopApply ai = {0, COOP_CAT_PROGRESS, B_INV, 1};
        CHECK(apply_value(inv, &ai, 1, &v) && v == 0);            /* a flag that starts true: "changed" is false */
        CHECK(!apply_value(inv, &ai, 0, &v));
        CoopApply it = {0, COOP_CAT_ITEMS, I_POUCH, 5};
        CHECK(apply_value(item, &it, 3, &v) && v == 5);
        CHECK(!apply_value(item, &it, 5, &v) && !apply_value(item, &it, 6, &v));   /* only raised */
        it.value = INT_MAX_ITEM;
        CHECK(apply_value(item, &it, 3, &v) && v == INT_MAX_ITEM);
        it.value = INT_MAX_ITEM + 1;
        CHECK(!apply_value(item, &it, 3, &v));                    /* past the game's counters */
        it.value = -1;
        CHECK(!apply_value(item, &it, -5, &v));
        CoopApply k = {0, COOP_CAT_KEYS, I_KEYS, KEY_MAX + 1};
        CHECK(!apply_value(keys, &k, 0, &v));                     /* past the most keys a dungeon is given */
        k.pool = 1, k.value = 1;
        CHECK(apply_value(keys, &k, 2, &v) && v == 1);            /* a pool counter shows the pool: down too */
        k.value = 2;
        CHECK(!apply_value(keys, &k, 2, &v));                     /* nothing to write */
        k.pool = 0, k.value = 3;
        CHECK(!apply_value(keys, &k, 2, &v));                     /* a pool category's value comes as a pool counter */
        CoopApply r = {1, COOP_CAT_RUPEES, F_RUPEES, 1000};
        CHECK(!apply_value(rup, &r, 99, &v));
        CHECK(!apply_value(NULL, &r, 0, &v));                     /* a flag this game does not have */
    }

    /* ---- the Int ring: a set of that hash pending, or a ring that does not read, holds a pool write back */
    {
        const uint64_t ring = galloc(12 * 8);
        st(mgr + C_INT + CN_RING, ring, 8), st(mgr + C_INT + CN_RING_CAP, 8, 4), st(mgr + C_INT + CN_RING_CTR, 0x300000 | 2, 4);
        st(ring + 4, I_OTHER, 4), st(ring + 12 + 4, F_RUPEES, 4);
        CHECK(int_pending(&c, mgr, F_RUPEES) && !int_pending(&c, mgr, I_KEYS));
        st(mgr + C_INT + CN_RING_CTR, 9, 4);
        CHECK(int_pending(&c, mgr, I_KEYS));                      /* more pending than the ring holds: not trusted */
        st(mgr + C_INT + CN_RING_CTR, 0, 4);
        CHECK(!int_pending(&c, mgr, F_RUPEES));
    }

    /* ---- the game's routines: the guest's registers as they were afterwards */
    {
        for (int i = 0; i < 31; i++) c.x[i] = 0x1000 + (uint64_t)i;
        const Ctx before = c;
        nsets = 0;
        CHECK(set_flag(&c, mgr, 0, plain[2], 1) && set_flag(&c, mgr, 1, I_POUCH, 7));
        CHECK(nsets == 2 && sets[0].fn == 0x806a2b20 && sets[0].mgr == mgr && sets[0].value == 1 && sets[0].hash == plain[2]);
        CHECK(sets[1].fn == 0x80183b70 && sets[1].value == 7 && sets[1].hash == I_POUCH);
        CHECK(!memcmp(&c, &before, sizeof c));
        int got = -1;
        CHECK(game_get_bool(&c, mgr, plain[1], &got) == 1 && got == 1 && !memcmp(&c, &before, sizeof c));
        CHECK(game_get_bool(&c, mgr, 0x7777777u, &got) == 0);
    }

    /* ---- the rings: a set of ours is made only while fewer than half of the container's slots are taken (the game ends when a
       ring is full, or when its drain empties the ring between a setter's taking a slot and finishing it) */
    {
        const uint64_t bool_word = mgr + C_BOOL + CN_RING_CTR, int_word = mgr + C_INT + CN_RING_CTR;
        const uint64_t int_ring = galloc(12 * 64);
        st(mgr + C_INT + CN_RING, int_ring, 8), st(mgr + C_INT + CN_RING_CAP, 64, 4);
        nsets = 0;
        st(bool_word, 31, 4);                                        /* 31 of 64 taken: room */
        CHECK(set_flag(&c, mgr, 0, plain[2], 1) && nsets == 1);
        st(bool_word, 32, 4);                                        /* half taken: no room */
        CHECK(!set_flag(&c, mgr, 0, plain[2], 1) && nsets == 1);
        st(bool_word, 64, 4);                                        /* full: the game would end */
        CHECK(!set_flag(&c, mgr, 0, plain[2], 1) && nsets == 1);
        st(bool_word, 3u << 28 | 5u << 20 | 31, 4);                  /* the finished slots and the round are not slots taken */
        CHECK(set_flag(&c, mgr, 0, plain[2], 1) && nsets == 2);
        st(bool_word, 0, 4);
        st(int_word, 40, 4);                                         /* the Int ring is its own: 40 taken, the Bool ring empty */
        CHECK(!set_flag(&c, mgr, 1, I_POUCH, 7) && nsets == 2 && set_flag(&c, mgr, 0, plain[2], 1) && nsets == 3);
        st(int_word, 0, 4);
        CHECK(set_flag(&c, mgr, 1, I_POUCH, 7) && nsets == 4);
        st(int_word, 65, 4);                                         /* more taken than the ring has: it does not read as one */
        CHECK(!set_flag(&c, mgr, 1, I_POUCH, 7) && nsets == 4);
        st(int_word, 0, 4);
        const uint64_t cap_at = mgr + C_BOOL + CN_RING_CAP, ring_at = mgr + C_BOOL + CN_RING;
        const uint32_t cap = (uint32_t)ld(cap_at, 4);
        const uint64_t ring = ld(ring_at, 8);
        st(cap_at, 0, 4);                                            /* no capacity */
        CHECK(!set_flag(&c, mgr, 0, plain[2], 1) && nsets == 4);
        st(cap_at, 0x200000, 4);                                     /* a capacity no ring has */
        CHECK(!set_flag(&c, mgr, 0, plain[2], 1) && nsets == 4);
        st(cap_at, cap, 4), st(ring_at, 0x1234, 8);                  /* slots outside the guest */
        CHECK(!set_flag(&c, mgr, 0, plain[2], 1) && nsets == 4);
        st(ring_at, ring, 8);
        CHECK(set_flag(&c, mgr, 0, plain[2], 1) && nsets == 5);
    }

    /* ---- what the game does when the player gets an item himself, after the room gave the item: the lift grade (an Enum), and the magic
       meter (the size is given by the game's own pickup, from Link's update: below) */
    {
        const uint64_t grade = add(3, F_LIFT_GRADE, 8, 0, (int32_t)lift_values[0], (int32_t)lift_values[0]);
        const uint32_t mp_hash = 0x76b18200u;                        /* PlayerStatus.MP, an Int: the magic in the meter (F_MAGIC_SIZE is its size) */
        const uint64_t magic = add(1, mp_hash, 8, 0, 0, 0), silver = add(1, lift_items[1], 8, 0, 0, 0);
        add(1, lift_items[0], 8, 0, 0, 0), add(1, lift_items[2], 8, 0, 0, 0);
        nsets = 0;
        G.mend_lift = G.mend_ocarina = 0, G.mend_lift_rank = 0;
        mend_note(I_POUCH, 3);                                       /* another item: nothing to do */
        mend_note(lift_items[0], 0);                                 /* a strength item at 0: nothing was given */
        CHECK(!G.mend_lift && !mend_lift(&c, mgr) && nsets == 0);
        mend_note(lift_items[0], 1);   /* the room gave the bracelet (the game's own count shows 0 until its drain) */
        CHECK(G.mend_lift == MEND_FRAMES && G.mend_lift_rank == 1);
        CHECK(mend_lift(&c, mgr) == 1 && nsets == 1 && sets[0].fn == 0x80400980 && sets[0].mgr == mgr && sets[0].hash == F_LIFT_GRADE &&
              sets[0].value == lift_values[1]);                      /* None to Low, by the Enum setter */
        st(grade + I_CURRENT, lift_values[1], 4);                    /* the game's drain made it Low */
        CHECK(mend_lift(&c, mgr) == 0 && !G.mend_lift && !G.mend_lift_rank && nsets == 1);   /* there: nothing more */
        st(silver + I_CURRENT, 1, 4);                                /* Silver Gauntlets given: Middle */
        mend_note(lift_items[1], 1);
        CHECK(mend_lift(&c, mgr) == 1 && nsets == 2 && sets[1].value == lift_values[2]);
        st(grade + I_CURRENT, lift_values[3], 4);                    /* High already: never lowered */
        CHECK(mend_lift(&c, mgr) == 0 && !G.mend_lift && nsets == 2);
        st(grade + I_CURRENT, 0x1234, 4);                            /* a value this file does not know: left alone */
        mend_note(lift_items[0], 1);
        CHECK(mend_lift(&c, mgr) == 0 && !G.mend_lift && nsets == 2);
        st(grade + I_CURRENT, lift_values[0], 4);                    /* the Enum's ring has no room: the mend waits and asks again */
        st(silver + I_CURRENT, 0, 4);
        mend_note(lift_items[0], 1);
        st(mgr + C_ENUM + CN_RING_CTR, 40, 4);
        CHECK(mend_lift(&c, mgr) == 0 && G.mend_lift == MEND_FRAMES - 1 && nsets == 2);
        st(mgr + C_ENUM + CN_RING_CTR, 0, 4);
        CHECK(mend_lift(&c, mgr) == 1 && nsets == 3 && sets[2].value == lift_values[1]);
        G.mend_lift = 1;                                             /* a grade that never shows: given up after its presents */
        st(grade + I_CURRENT, lift_values[0], 4);
        CHECK(mend_lift(&c, mgr) == 1 && !G.mend_lift && !G.mend_lift_rank && nsets == 4);
        CHECK(mend_lift(&c, mgr) == 0 && nsets == 4);
        /* ---- a shared magic meter. The game writes the magic it holds back into PlayerStatus.MP at every frame, behind any set from outside
           (a solo game: MP 100 and 240 in one drain, ours first), so no set of the size or of the magic fills the bar; what changes the
           held magic is the game's own pickup: the Magic Meter writes size and magic together while the size is 0, Double Magic always.
           The present thread only notes the size the room gave; Link's update (mend_meter, under the progress ticket) gives the item. */
        const uint64_t size = entry_of(&c, mgr, C_INT, INT_SIZE, F_MAGIC_SIZE);
        const uint64_t events_holder = galloc(8), events = galloc(112);   /* the event manager: [[0x84c9e090] + 104] is the playing event */
        st(0x84c9e090ull, events_holder, 8), st(events_holder, events, 8), st(events + 104, 0, 8);
        ProgressWrite w = {.ctx = &c, .mgr = mgr};
        const CoopApply size240 = {0, COOP_CAT_ITEMS, F_MAGIC_SIZE, 240}, size480 = {0, COOP_CAT_ITEMS, F_MAGIC_SIZE, 480};
        const CoopApply meter = {.cat = COOP_CAT_N, .hash = F_MAGIC_SIZE}, mend = {.cat = COOP_CAT_N};
        nsets = npouch = 0, pouch_status = 2, hos_oot_coop_meter_wanted = 0, logat = 0, logbuf[0] = 0;
        G.meter_want = G.meter_wait = G.meter_gives = 0;
        st(size + I_CURRENT, 0, 4);
        /* a room's 240 to a player with no meter: not set (no flag set of the size, none of the magic), nothing given by the present; the
           game thread is asked. The Magic Meter is given once and waited for, and the game's drain shows the size */
        CHECK(progress_write(&w, &size240) == 0 && nsets == 0 && npouch == 0 && G.meter_want == 240 && hos_oot_coop_meter_wanted);
        CHECK(progress_write(&w, &meter) == 1 && npouch == 1 && !strcmp(pouch[0].name, "Item_FairyBless_MP") && pouch[0].delta == 1);
        CHECK(strstr(logbuf, "Item_FairyBless_MP"));
        for (int i = 0; i < METER_WAIT; i++) CHECK(progress_write(&w, &meter) == 0);   /* waiting for the drain: no second give */
        CHECK(npouch == 1 && G.meter_want == 240);
        st(size + I_CURRENT, 240, 4);                                /* the pickup's size shows: done */
        CHECK(progress_write(&w, &meter) == 0 && !G.meter_want && !G.meter_gives && npouch == 1 && strstr(logbuf, "meter is 240"));
        CHECK(progress_write(&w, &meter) == 0 && npouch == 1);       /* nothing wanted: nothing asked */
        /* a room's 480 to a player with 240: Double Magic */
        CHECK(progress_write(&w, &size480) == 0 && G.meter_want == 480);
        CHECK(progress_write(&w, &meter) == 1 && npouch == 2 && !strcmp(pouch[1].name, "Item_FairyBless_MPDouble"));
        st(size + I_CURRENT, 480, 4);
        CHECK(progress_write(&w, &meter) == 0 && !G.meter_want && npouch == 2);
        /* only raised: a smaller or equal size than the player's is refused before it is noted, and a size the game shows at once is not given */
        CHECK(progress_write(&w, &size240) == 0 && progress_write(&w, &size480) == 0 && !G.meter_want && npouch == 2 && !hos_oot_coop_meter_wanted);
        st(size + I_CURRENT, 0, 4);
        CHECK(progress_write(&w, &size480) == 0 && G.meter_want == 480);
        CHECK(progress_write(&w, &size240) == 0 && G.meter_want == 480);   /* a lower one never lowers what is wanted */
        st(size + I_CURRENT, 480, 4);                                /* the player's own pickup came first */
        CHECK(progress_write(&w, &meter) == 0 && !G.meter_want && npouch == 2);
        /* a room's 480 to a player with 0: Double Magic at once (it writes size and magic whatever the size is: a solo game filled the bar from
           size 0 with it, and with the Magic Meter first and Double Magic after it; the Magic Meter's pickup only writes from size 0, so it is
           asked only for a room's size it gives: 240 or less, to a player with none) */
        st(size + I_CURRENT, 0, 4), npouch = 0;
        CHECK(progress_write(&w, &size480) == 0 && G.meter_want == 480);
        CHECK(progress_write(&w, &meter) == 1 && npouch == 1 && !strcmp(pouch[0].name, "Item_FairyBless_MPDouble") && pouch[0].delta == 1);
        st(size + I_CURRENT, 480, 4);
        CHECK(progress_write(&w, &meter) == 0 && !G.meter_want && npouch == 1);
        st(size + I_CURRENT, 100, 4), npouch = 0;                    /* a size the Magic Meter would not write over (it needs 0): Double Magic */
        CHECK(progress_write(&w, &size240) == 0 && G.meter_want == 240);
        CHECK(progress_write(&w, &meter) == 1 && npouch == 1 && !strcmp(pouch[0].name, "Item_FairyBless_MPDouble"));
        st(size + I_CURRENT, 240, 4);
        CHECK(progress_write(&w, &meter) == 0 && !G.meter_want && npouch == 1);
        /* what holds a give back: the pouch not ready (nothing happened: asked again after the wait), the game's rings with no room, an event
           playing, the game's flags made anew (the present binds again) */
        st(size + I_CURRENT, 0, 4), npouch = 0, pouch_status = -1;
        CHECK(progress_write(&w, &size240) == 0 && progress_write(&w, &meter) == 0 && npouch == 1);
        for (int i = 0; i < METER_WAIT; i++) CHECK(progress_write(&w, &meter) == 0);
        pouch_status = 2;
        CHECK(npouch == 1 && progress_write(&w, &meter) == 1 && npouch == 2 && G.meter_want == 240);
        G.meter_wait = G.meter_gives = 0, npouch = 0;                /* (the size still shows 0) */
        st(mgr + C_INT + CN_RING_CTR, 40, 4);
        CHECK(progress_write(&w, &meter) == 0 && npouch == 0);
        st(mgr + C_INT + CN_RING_CTR, 0, 4), st(mgr + C_BOOL + CN_RING_CTR, 40, 4);
        CHECK(progress_write(&w, &meter) == 0 && npouch == 0);
        st(mgr + C_BOOL + CN_RING_CTR, 0, 4), st(events + 104, 1, 8);
        CHECK(progress_write(&w, &meter) == 0 && npouch == 0);
        st(events + 104, 0, 8);
        const uint64_t holder = ld(0x84c9e180ull, 8), kept = ld(holder, 8);
        st(holder, mgr + 8, 8);
        CHECK(progress_write(&w, &meter) == 0 && npouch == 0);
        st(holder, kept, 8);
        CHECK(progress_write(&w, &meter) == 1 && npouch == 1 && !strcmp(pouch[0].name, "Item_FairyBless_MP"));
        /* a size the game never shows: the item is asked again after each wait, at most METER_GIVES times, then given up */
        G.meter_wait = G.meter_gives = 0, npouch = 0, logat = 0, logbuf[0] = 0;
        for (int i = 0; i < METER_GIVES * (METER_WAIT + 2); i++) progress_write(&w, &meter);
        CHECK(npouch == METER_GIVES && !G.meter_want && !G.meter_gives && strstr(logbuf, "gave up"));
        /* the lift grade's and the ocarina's mends are asked by another payload and never give the item; the item's payload never raises a grade */
        st(size + I_CURRENT, 0, 4), npouch = 0, nsets = 0;
        CHECK(progress_write(&w, &size240) == 0 && G.meter_want == 240);
        mend_note(lift_items[0], 1);
        CHECK(G.mend_lift == MEND_FRAMES && progress_write(&w, &mend) == 1 && nsets == 1 && sets[0].hash == F_LIFT_GRADE && npouch == 0);
        CHECK(progress_write(&w, &meter) == 1 && npouch == 1 && nsets == 1);
        for (int i = 0; i < nsets; i++) CHECK(sets[i].hash != mp_hash && sets[i].hash != F_MAGIC_SIZE);   /* never a set of the size or the magic */
        CHECK(ld(magic + I_CURRENT, 4) == 0);                        /* the magic in the meter is the game's own to change */
        G.mend_lift = 0, G.mend_lift_rank = 0, G.meter_want = G.meter_wait = G.meter_gives = 0, hos_oot_coop_meter_wanted = 0;
        st(0x84c9e090ull, 0, 8);                                     /* (no event manager again: the chat's checks below start from an unknown one) */
    }

    /* ---- the ocarina the room gave: PlayerStatus.EquipOcarina, a String64 that is "" until Link gets an ocarina himself and names the
       one D-pad Left takes out, is pushed through the game's own String64 queue (f_8378b9b0: its drain then writes the live text AND the
       saved copy; a write into the live buffer alone is put back by the next scene load, issue 57 of the other co-op) */
    {
        const uint64_t fairy = add(1, F_OCARINA_FAIRY, 32, 0, 0, 0), time = add(1, F_OCARINA_TIME, 32, 0, 0, 0);
        const uint64_t equip = add_string(F_EQUIP_OCARINA, "");
        const uint64_t text = ld(equip + 0x68, 8), sp = c.x[31];
        npushes = 0, G.mend_ocarina = G.ocarina_wait = 0, G.ocarina_pushed = 0, logat = 0, logbuf[0] = 0;
        mend_note(F_OCARINA_FAIRY, 0), mend_note(I_POUCH, 3);        /* nothing given, another item: nothing to do */
        CHECK(!G.mend_ocarina && mend_ocarina(&c, mgr) == 0 && npushes == 0);
        mend_note(F_OCARINA_FAIRY, 1);   /* the room gave the Fairy Ocarina (the game's own count shows 0 until its drain) */
        CHECK(G.mend_ocarina == MEND_FRAMES);
        CHECK(mend_ocarina(&c, mgr) == 0 && npushes == 0 && G.mend_ocarina == MEND_FRAMES - 1);   /* it waits for the count to show */
        st(fairy + I_CURRENT, 1, 4);
        CHECK(mend_ocarina(&c, mgr) == 1 && npushes == 1);
        CHECK(pushes[0].mgr == mgr + 0x608 && pushes[0].hash == F_EQUIP_OCARINA && !strcmp(pushes[0].text, "Item_Ocarina_Fairy"));
        CHECK(pushes[0].arg == pushes[0].sp && pushes[0].sp < sp && c.x[31] == sp);   /* {text, hash} below the stack pointer; the registers come back */
        CHECK(strstr(logbuf, "ocarina '' -> 'Item_Ocarina_Fairy'"));
        for (int i = 0; i < OCARINA_WAIT; i++) CHECK(mend_ocarina(&c, mgr) == 0);   /* a pushed name waits for the drain: no second push */
        CHECK(npushes == 1);
        memcpy(GP(text), "Item_Ocarina_Fairy", 19);                /* the game's drain wrote the live text (and the saved copy) */
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && !G.ocarina_pushed && npushes == 1);
        CHECK(strstr(logbuf, "ocarina is 'Item_Ocarina_Fairy'"));
        mend_note(F_OCARINA_TIME, 1);                                /* the Ocarina of Time given later: it replaces the Fairy Ocarina's name */
        st(time + I_CURRENT, 1, 4);
        CHECK(mend_ocarina(&c, mgr) == 1 && npushes == 2 && !strcmp(pushes[1].text, "Item_Ocarina_Time"));
        memcpy(GP(text), "Item_Ocarina_Time", 18);
        for (int i = 0; i <= OCARINA_WAIT; i++) mend_ocarina(&c, mgr);
        CHECK(!G.mend_ocarina && npushes == 2);
        st(time + I_CURRENT, 0, 4);                                  /* never lowered: the Time name stays when only the Fairy Ocarina is counted */
        mend_note(F_OCARINA_FAIRY, 1);
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && npushes == 2);
        memcpy(GP(text), "Item_Something_Else", 20);               /* a name this file does not know is left alone */
        mend_note(F_OCARINA_FAIRY, 1);
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && npushes == 2);
        memcpy(GP(text), "", 1);                                    /* "" again: the ring has no room, so the mend waits and asks again */
        mend_note(F_OCARINA_FAIRY, 1);
        st(mgr + 0x608 + 0x38, 40, 4);
        CHECK(mend_ocarina(&c, mgr) == 0 && npushes == 2 && G.mend_ocarina == MEND_FRAMES - 1);
        st(mgr + 0x608 + 0x38, 0, 4);
        const uint64_t ring = ld(mgr + 0x608 + 0x30, 8);
        st(mgr + 0x608 + 0x30, 0x1234, 8);                           /* slots outside the guest: nothing is called */
        CHECK(mend_ocarina(&c, mgr) == 0 && npushes == 2);
        st(mgr + 0x608 + 0x30, ring, 8);
        CHECK(mend_ocarina(&c, mgr) == 1 && npushes == 3 && !strcmp(pushes[2].text, "Item_Ocarina_Fairy"));
        G.ocarina_wait = 0, G.mend_ocarina = 5, G.ocarina_pushed = 0;
        st(text, 0x01, 1);                                           /* a text that is not plain printable ASCII: left alone */
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && npushes == 3);
        memcpy(GP(text), "", 1);
        st(fairy + I_CURRENT, 0, 4);                                 /* no ocarina counted after all the presents: given up */
        G.mend_ocarina = 2;
        CHECK(mend_ocarina(&c, mgr) == 0 && mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && npushes == 3);
        CHECK(!push_string(&c, mgr, F_EQUIP_OCARINA, "a\001b") && !push_string(&c, mgr, F_EQUIP_OCARINA,
              "0123456789012345678901234567890123456789012345678901234567890123") && npushes == 3);   /* only printable text of at most 63 bytes */
        CHECK(push_string(&c, mgr, F_EQUIP_OCARINA, "012345678901234567890123456789012345678901234567890123456789012") && npushes == 4 &&
              strlen(pushes[3].text) == 63);
    }

    /* ---- the ocarina's piece in Link's hands. The name in PlayerStatus.EquipOcarina is not what takes the ocarina out: the game puts it into Link's equipment only when
       it asks the equipment user for the accessory kinds (f_82e16c80(eu, kind); 13 and 16 read EquipOcarina), at a load and each time Link is made. A name pushed while
       Link stands there asks nothing by itself (the squadala pair: the name read back, D-pad Left took nothing out). So once the mend has the name right, Link's
       update asks the game for kinds 13 and 16, once, under the progress writer's ticket (the payload F_EQUIP_OCARINA of the mends' category, with Link's actor):
       when the live name read as the same ocarina's for OCARINA_STABLE updates in a row, with no event playing, Link's equipment user at hand and the manager the
       bound one. Never before the mend concluded, never twice for a wish, and a save that changes drops the wish (the bind, below). */
    {
        const uint64_t equip = entry_of(&c, mgr, C_STRING64, S64_SIZE, F_EQUIP_OCARINA), text = ld(equip + 0x68, 8);
        const uint64_t fairy = entry_of(&c, mgr, C_INT, INT_SIZE, F_OCARINA_FAIRY), time = entry_of(&c, mgr, C_INT, INT_SIZE, F_OCARINA_TIME);
        const uint64_t actor = galloc(0x400), parts = galloc(0x300), eu = galloc(0x1400);   /* Link, his components (+0x270), the equipment user ([+0x200], +0x18 the owner) */
        const uint64_t events_holder = galloc(8), events = galloc(112);
        st(actor + 0x270, parts, 8), st(parts + 0x200, eu, 8), st(eu + 0x18, actor, 8);
        st(0x84c9e090ull, events_holder, 8), st(events_holder, events, 8), st(events + 104, 0, 8);
        const ProgressWrite w = {.ctx = &c, .mgr = mgr, .actor = actor};
        c.x[19] = 7;
        const uint64_t sp0 = c.x[31];
        const unsigned stray0 = stray;                               /* (a link of Link's chain that does not read is never followed) */
        nrefresh = 0, refresh_answer = 1, refresh_missing = 0, G.ocarina_wish = 0, G.ocarina_seen = 0, hos_oot_coop_ocarina_wanted = 0, logat = 0, logbuf[0] = 0;
        put_text(text, "Item_Ocarina_Time"), st(time + I_CURRENT, 1, 4);
        CHECK(looks(&w, 60) == 0 && nrefresh == 0 && !G.ocarina_seen && !strstr(logbuf, "equipment"));   /* nothing wished: nothing asked, whatever the name is */
        /* the mend: the name pushed, the drain's text shown, the mend's wait not over: it has not concluded, so nothing is wished or asked */
        put_text(text, ""), st(fairy + I_CURRENT, 1, 4), st(time + I_CURRENT, 0, 4);
        G.mend_ocarina = G.ocarina_wait = 0, G.ocarina_pushed = 0, npushes = 0;
        mend_note(F_OCARINA_FAIRY, 1);
        CHECK(mend_ocarina(&c, mgr) == 1 && npushes == 1 && !G.ocarina_wish);
        put_text(text, "Item_Ocarina_Fairy");
        for (int i = 0; i < OCARINA_WAIT; i++) CHECK(mend_ocarina(&c, mgr) == 0 && !G.ocarina_wish && !hos_oot_coop_ocarina_wanted);
        CHECK(looks(&w, 2 * OCARINA_STABLE) == 0 && nrefresh == 0 && !G.ocarina_seen);
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && G.ocarina_wish && hos_oot_coop_ocarina_wanted);   /* concluded, the name is right: wanted */
        CHECK(looks(&w, OCARINA_STABLE - 1) == 0 && nrefresh == 0 && G.ocarina_seen == OCARINA_STABLE - 1);   /* 29 updates in a row: not yet */
        CHECK(looks(&w, 1) == 1 && nrefresh == 2);                                                           /* the 30th: asked */
        CHECK(refreshes[0].eu == eu && refreshes[0].kind == 13 && refreshes[1].eu == eu && refreshes[1].kind == 16);   /* both slots, with Link's equipment user, in this order */
        CHECK(c.x[31] == sp0 && c.x[19] == 7);                                                               /* the registers come back */
        CHECK(!G.ocarina_wish && !G.ocarina_seen && !hos_oot_coop_ocarina_wanted);
        CHECK(strstr(logbuf, "coop: sync: Link's equipment asked for the ocarina 'Item_Ocarina_Fairy' (slots 13 and 16, the game answered 1 and 1)"));
        CHECK(looks(&w, 200) == 0 && nrefresh == 2);                                                         /* one wish, one call */
        ocarina_wish(), ocarina_wish();                                                                      /* a wish made twice is one */
        CHECK(looks(&w, OCARINA_STABLE) == 1 && nrefresh == 4 && looks(&w, 100) == 0 && nrefresh == 4);
        /* the other ends of the mend: a name that was there already (nothing pushed), a better one than asked; a name this file does not know and a text that is not
           a name are left alone and not asked for */
        G.mend_ocarina = G.ocarina_wait = 0, G.ocarina_pushed = 0, npushes = 0, nrefresh = 0;
        mend_note(F_OCARINA_FAIRY, 1);
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && npushes == 0 && G.ocarina_wish && hos_oot_coop_ocarina_wanted);
        ocarina_drop();
        put_text(text, "Item_Ocarina_Time"), mend_note(F_OCARINA_FAIRY, 1);
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && npushes == 0 && G.ocarina_wish);
        ocarina_drop();
        put_text(text, "Item_Something_Else"), mend_note(F_OCARINA_FAIRY, 1);
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && !G.ocarina_wish && !hos_oot_coop_ocarina_wanted);
        st(text, 0x01, 1), mend_note(F_OCARINA_FAIRY, 1);
        CHECK(mend_ocarina(&c, mgr) == 0 && !G.mend_ocarina && !G.ocarina_wish && !hos_oot_coop_ocarina_wanted);
        put_text(text, "Item_Ocarina_Fairy"), st(fairy + I_CURRENT, 0, 4), mend_note(F_OCARINA_FAIRY, 1);
        CHECK(mend_ocarina(&c, mgr) == 0 && G.mend_ocarina == MEND_FRAMES - 1 && !G.ocarina_wish);           /* the counts show nothing yet: the mend looks again */
        G.mend_ocarina = 0, st(fairy + I_CURRENT, 1, 4);
        /* an event playing: nothing is asked, and the count starts again when it ends (an event in the middle of the count too) */
        ocarina_wish();
        st(events + 104, 1, 8);
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && G.ocarina_wish && !G.ocarina_seen);
        st(events + 104, 0, 8);
        CHECK(looks(&w, OCARINA_STABLE - 1) == 0 && nrefresh == 0 && looks(&w, 1) == 1 && nrefresh == 2);
        ocarina_wish(), nrefresh = 0;
        CHECK(looks(&w, 20) == 0);
        st(events + 104, 1, 8);
        CHECK(looks(&w, 1) == 0 && !G.ocarina_seen);
        st(events + 104, 0, 8);
        CHECK(looks(&w, OCARINA_STABLE - 1) == 0 && nrefresh == 0 && looks(&w, 1) == 1 && nrefresh == 2);
        /* the name does not read, is none, is not an ocarina's, or changes at each update: never asked; then it reads the same 30 times, and what it reads is named */
        ocarina_wish(), nrefresh = 0;
        st(text, 0x01, 1);
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && G.ocarina_wish && !G.ocarina_seen);
        put_text(text, "");
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && !G.ocarina_seen);
        put_text(text, "Item_Something_Else");
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && !G.ocarina_seen);
        for (int i = 0; i < 100; i++) {
            put_text(text, i & 1 ? "Item_Ocarina_Time" : "Item_Ocarina_Fairy");
            CHECK(looks(&w, 1) == 0);
        }
        CHECK(nrefresh == 0 && G.ocarina_wish);
        put_text(text, ""), looks(&w, 1);                            /* (the changing name's last count ends) */
        put_text(text, "Item_Ocarina_Time"), logat = 0, logbuf[0] = 0;
        CHECK(looks(&w, OCARINA_STABLE - 1) == 0 && nrefresh == 0 && looks(&w, 1) == 1 && nrefresh == 2);
        CHECK(strstr(logbuf, "asked for the ocarina 'Item_Ocarina_Time' (slots 13 and 16"));
        /* Link's equipment user that does not read as his: another owner, none, outside the guest; Link's components none or outside; no actor */
        ocarina_wish(), nrefresh = 0;
        st(eu + 0x18, actor + 8, 8);
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && G.ocarina_wish && !G.ocarina_seen);
        st(eu + 0x18, actor, 8), st(parts + 0x200, 0, 8);
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && !G.ocarina_seen);
        st(parts + 0x200, 0x1234, 8);
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && !G.ocarina_seen);
        st(parts + 0x200, eu, 8), st(actor + 0x270, 0, 8);
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && !G.ocarina_seen);
        st(actor + 0x270, 0x1234, 8);
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && !G.ocarina_seen);
        st(actor + 0x270, parts, 8);
        const ProgressWrite none = {.ctx = &c, .mgr = mgr, .actor = 0};
        CHECK(looks(&none, 100) == 0 && nrefresh == 0 && !G.ocarina_seen);
        CHECK(looks(&w, OCARINA_STABLE - 1) == 0 && nrefresh == 0 && looks(&w, 1) == 1 && nrefresh == 2);   /* it reads again: the count starts from nothing */
        /* the game's flags made anew (the manager is not the one bound): nothing is asked */
        ocarina_wish(), nrefresh = 0;
        const uint64_t holder = ld(0x84c9e180ull, 8), kept = ld(holder, 8);
        st(holder, mgr + 8, 8);
        CHECK(looks(&w, 100) == 0 && nrefresh == 0 && G.ocarina_wish && !G.ocarina_seen);
        st(holder, kept, 8);
        CHECK(looks(&w, OCARINA_STABLE - 1) == 0 && nrefresh == 0 && looks(&w, 1) == 1 && nrefresh == 2);
        /* a build without the routine: nothing is called, nothing crashes, the wish is dropped (with a line) */
        ocarina_wish(), nrefresh = 0, refresh_missing = 1, logat = 0, logbuf[0] = 0;
        CHECK(looks(&w, 2 * OCARINA_STABLE) == 0 && nrefresh == 0 && !G.ocarina_wish && !hos_oot_coop_ocarina_wanted && strstr(logbuf, "equipment refresh"));
        refresh_missing = 0;
        /* the routine's answer is in the line: a game that does not take the request says so, and the wish is over all the same */
        ocarina_wish(), nrefresh = 0, refresh_answer = 0, logat = 0, logbuf[0] = 0;
        CHECK(looks(&w, OCARINA_STABLE) == 1 && nrefresh == 2 && !G.ocarina_wish && strstr(logbuf, "the game answered 0 and 0"));
        CHECK(looks(&w, 100) == 0 && nrefresh == 2);
        refresh_answer = 1;
        CHECK(stray == stray0);
        st(0x84c9e090ull, 0, 8);
        ocarina_drop();
    }

    /* ---- the check before anything is shared: the table against the game's getter */
    {
        int n = 0;
        lie = 0;
        CHECK(check_table(&c, mgr, &n) == 0 && n >= CHECK_FLAGS / 2 + 4);
        lie = 1;
        CHECK(check_table(&c, mgr, &n) == n && n >= CHECK_FLAGS / 2);   /* every one differs: a table read otherwise */
        CHECK(strstr(logbuf, "by the game's getter") != NULL);
        lie = 0;
    }

    /* ---- binding a save: the table checked against the getter once per table; one that reads otherwise shares nothing */
    {
        G.mgr = 0, G.nflags = 0, G.bound = 0, G.checked = 0, G.refused = 0;
        lie = 1;
        bind_tables(&c, mgr);
        CHECK(!G.bound && G.refused && strstr(logbuf, "progress sync shares nothing"));
        lie = 0;
        bind_tables(&c, mgr);
        CHECK(!G.bound && G.refused);                             /* the same table: still refused */
        G.mgr = 0;                                                /* the game made its flags anew: checked again */
        G.meter_want = 480, G.meter_wait = 5, G.meter_gives = 2, hos_oot_coop_meter_wanted = 1;   /* (a size the room gave the save before) */
        G.ocarina_wish = 1, G.ocarina_seen = 7, hos_oot_coop_ocarina_wanted = 1;                  /* (an ocarina the room gave the save before: the game's equipment is not asked for another) */
        bind_tables(&c, mgr);
        CHECK(G.bound && !G.refused && G.nflags == 55 && strstr(logbuf, "the flag table reads as the game's getter does"));
        CHECK(!G.meter_want && !G.meter_wait && !G.meter_gives && !hos_oot_coop_meter_wanted);   /* another save is never given it */
        CHECK(!G.ocarina_wish && !G.ocarina_seen && !hos_oot_coop_ocarina_wanted);                 /* nor asked for its ocarina */
        G.bound = 0, lock_held = 1;
        bind_tables(&c, mgr);
        CHECK(!G.bound);                                          /* the co-op thread holds the engine: the next frame */
        lock_held = 0;
    }

    /* ---- the gate: a save played, Link in the world, the clock running, no load and no scene change */
    {
        const uint64_t holder = galloc(0x500), actor = galloc(0x400), name = galloc(16);
        memcpy(GP(name), "Player", 7);
        st(0x84e571d0ull, holder, 8), st(holder + 0x480, actor, 8), st(actor + 0x20, name, 8);
        const float pos[3] = {12.5f, 3.0f, -40.0f};
        memcpy(GP(actor + 0x31c), pos, sizeof pos);
        G.mgr = mgr, G.clock_entry = 0, G.clock = 0, G.loaded = 0, G.titles = 0, G.bound = 0;
        st(e_clock + I_CURRENT, 500, 4);
        CHECK(!gate(&c, mgr));                                    /* a save's clock appeared: loaded, play from its next tick */
        CHECK(G.loaded == 1);
        now_ms += 1000, st(e_clock + I_CURRENT, 501, 4);
        CHECK(gate(&c, mgr));
        G.bound = 1;
        const uint64_t tr = entry_lookup(mgr, C_BOOL, BOOL_SIZE, transition_flags[2]);
        st(tr + B_CURRENT, 1, 1);
        CHECK(!gate(&c, mgr) && G.bound);                         /* a scene change: paused, the save stays bound */
        st(tr + B_CURRENT, 0, 1);
        CHECK(gate(&c, mgr));
        now_ms += CLOCK_MS + 1;
        CHECK(!gate(&c, mgr));                                    /* the clock stopped (a menu): paused */
        now_ms += 1000, st(e_clock + I_CURRENT, 502, 4);
        CHECK(gate(&c, mgr));
        memcpy(GP(name), "Npc_Zz", 7);
        CHECK(!gate(&c, mgr));                                    /* no Player actor */
        memcpy(GP(name), "Player", 7);
        const float origin[3] = {0, 0, 0};
        memcpy(GP(actor + 0x31c), origin, sizeof origin);
        CHECK(!gate(&c, mgr));                                    /* Link not placed yet */
        memcpy(GP(actor + 0x31c), pos, sizeof pos);
        CHECK(gate(&c, mgr));
        hos_oot_coop_rom_open("rom:/Event/EventFlow/OtherEvent.bfevfl");
        CHECK(gate(&c, mgr) && G.bound);
        hos_oot_coop_rom_open("rom:/Event/EventFlow/TitleEvent.bfevfl");
        now_ms += 1000, st(e_clock + I_CURRENT, 503, 4);
        CHECK(!gate(&c, mgr) && !G.bound && !G.loaded);           /* the title screen: its clock ticks on, nothing is read */
        CHECK(strstr(logbuf, "the title screen came back") != NULL);
        now_ms += 1000, st(e_clock + I_CURRENT, 504, 4);
        CHECK(!gate(&c, mgr));
        now_ms += 1000, st(e_clock + I_CURRENT, 9000, 4);         /* a save is loaded */
        CHECK(!gate(&c, mgr) && G.loaded);
        now_ms += 1000, st(e_clock + I_CURRENT, 9001, 4);
        CHECK(gate(&c, mgr));
        const uint64_t loading = entry_lookup(mgr, C_BOOL, BOOL_SIZE, F_LOADING);
        G.bound = 1;
        st(loading + B_CURRENT, 1, 1);
        CHECK(!gate(&c, mgr) && !G.bound);                        /* a save loading: unbound, bound again after */
        st(loading + B_CURRENT, 0, 1);
        now_ms += 1000, st(e_clock + I_CURRENT, 9002, 4);
        CHECK(gate(&c, mgr));
        hos_oot_coop_rom_open("rom:/Event/EventFlow/TitleEvent.bfevfl");   /* counted with co-op off too: see the switch */
        CHECK(title_starts == 2);
    }

    /* ---- independent area/total clocks and the real engine's acceptance/copy generation ----
       Do not derive both fake entries from F_PLAY_CLOCK: the wrong binding must really observe the area reset. */
    {
        uint64_t total = entry_lookup(mgr, C_UINT, INT_SIZE, 0xe573f564u);
        uint64_t area = entry_lookup(mgr, C_UINT, INT_SIZE, 0xe53eb6d1u);
        if (!total) total = add(2, 0xe573f564u, 8, 0, 0, 0);
        if (!area) area = add(2, 0xe53eb6d1u, 8, 0, 0, 0);
        CHECK(total != area);
        G.clock_entry = 0, G.clock = 0, G.clock_at = 0, G.loaded = 0, G.bound = 0;
        G.titles = title_starts, G.looked = 1;
        G.eng = coop_sync_new(1234, G.schema);
        CHECK(G.eng != NULL);
        if (!G.eng) return 1;
        uint8_t seed[32] = {42};
        const int ids[] = {1};
        const uint64_t sessions[] = {1234};
        CoopRules rules;
        coop_rules_default(&rules);
        coop_sync_seed(G.eng, seed);
        coop_sync_name(G.eng, "Clock test");
        coop_sync_room(G.eng, "23456789BCDFGHJKMN", 1, ids, sessions, 1, 1, now_ms);
        coop_sync_settings(G.eng, &rules, 1);
        coop_sync_limits(G.eng, limit_fn, NULL);
        st(total + I_CURRENT, 10000, 4), st(area + I_CURRENT, 416, 4);
        CHECK(!gate(&c, mgr));
        now_ms += 1000;
        st(total + I_CURRENT, 10001, 4), st(area + I_CURRENT, 417, 4);
        CHECK(gate(&c, mgr));
        bind_tables(&c, mgr);
        CHECK(G.bound);
        coop_sync_tick(G.eng, now_ms, discard_message, NULL);
        CoopOffer before, after;
        CHECK(coop_sync_offer(G.eng, &before, now_ms) && !before.accepted);
        CHECK(coop_sync_accept(G.eng, before.token) && coop_sync_copy_wanted(G.eng) && !coop_sync_open(G.eng));
        int copies = 1;
        coop_sync_copied(G.eng, 1);
        CHECK(coop_sync_offer(G.eng, &before, now_ms) && before.accepted && before.copy == 1 && coop_sync_open(G.eng));

        /* The common area change, under each existing transition flag: total time keeps advancing, area time resets.
           Warp, debug teleport, doors and loading zones all keep the same accepted save and its already-made copy. */
        for (int route = 0; route < 4; route++) {
            const uint64_t transition = entry_lookup(mgr, C_BOOL, BOOL_SIZE, transition_flags[route]);
            st(transition + B_CURRENT, 1, 1);
            now_ms += 1000;
            st(total + I_CURRENT, ld(total + I_CURRENT, 4) + 1, 4), st(area + I_CURRENT, 0, 4);
            CHECK(!gate(&c, mgr) && G.bound);
            st(transition + B_CURRENT, 0, 1);
            now_ms += 1000;
            st(total + I_CURRENT, ld(total + I_CURRENT, 4) + 1, 4), st(area + I_CURRENT, 1, 4);
            CHECK(gate(&c, mgr));
            if (!G.bound) bind_tables(&c, mgr);   /* the real present path: a false unbind would re-offer and recopy */
            CHECK(coop_sync_offer(G.eng, &after, now_ms) && after.accepted && after.token == before.token &&
                  after.copy == 1 && !coop_sync_copy_wanted(G.eng) && coop_sync_open(G.eng) && copies == 1);
        }

        /* Another slot; the same slot loaded again from the file menu (even with unchanged total time); a new game.
           Every one is a new offer, and the real engine blocks applying values until that offer is accepted/copied. */
        const uint64_t loading = entry_lookup(mgr, C_BOOL, BOOL_SIZE, F_LOADING);
        for (int load = 0; load < 3; load++) {
            CHECK(coop_sync_offer(G.eng, &before, now_ms) && before.accepted);
            if (load < 2) {
                st(loading + B_CURRENT, 1, 1);
                CHECK(!gate(&c, mgr) && !G.bound);
                st(loading + B_CURRENT, 0, 1);
                if (load == 0) st(total + I_CURRENT, 600, 4), st(area + I_CURRENT, 73, 4);
            } else {
                hos_oot_coop_rom_open("rom:/Event/EventFlow/TitleEvent.bfevfl");
                CHECK(!gate(&c, mgr) && !G.bound && !G.loaded);
                st(total + I_CURRENT, 0, 4), st(area + I_CURRENT, 0, 4);
            }
            if (gate(&c, mgr) && !G.bound) bind_tables(&c, mgr);
            now_ms += 1000;
            st(total + I_CURRENT, ld(total + I_CURRENT, 4) + 1, 4);
            st(area + I_CURRENT, ld(area + I_CURRENT, 4) + 1, 4);
            CHECK(gate(&c, mgr));
            if (!G.bound) bind_tables(&c, mgr);
            CHECK(coop_sync_offer(G.eng, &after, now_ms) && !after.accepted && after.new_save &&
                  after.token != before.token && after.copy == 0 && !coop_sync_open(G.eng));
            CHECK(!coop_sync_accept(G.eng, before.token));
            CHECK(coop_sync_accept(G.eng, after.token) && coop_sync_copy_wanted(G.eng) && !coop_sync_open(G.eng));
            coop_sync_copied(G.eng, 1), copies++;
            CHECK(coop_sync_open(G.eng) && !coop_sync_copy_wanted(G.eng) && copies == load + 2);
        }
        coop_sync_free(G.eng), G.eng = NULL, G.bound = 0;
    }

    check_try_again(&c);

    /* ---- the switch: progress sync on at the game's start (HOS_COOP, or coop= in the options file), or later, when the
       session calls back for the first time (co-op switched on in the Co-op tab); the session's hooks registered always */
    {
#define FRESH(starts) do { \
        G.state = ST_UNSEEN, G.on = 0, G.probe = 0, G.probed = 0, G.bound = 0, G.looked = 0, G.loaded = 0, G.titles = 0; \
        G.clock = 0, G.clock_at = 0, title_starts = (starts), env_coop = env_probe = NULL, ini_coop = 0; \
        memset(&hooks, 0, sizeof hooks), rules_said = views = scans = applies = probes = 0; } while (0)
        uint32_t clock = 20000;
#define TICK() (now_ms += 1000, st(e_clock + I_CURRENT, ++clock, 4))
        CoopView view;
        memset(&view, 0, sizeof view);

        /* off at the start: the present reads nothing, and the hooks are registered all the same */
        FRESH(1);
        const unsigned off_reads = guest_reads;
        const int off_sets = nsets;
        TICK(), hos_oot_coop_present(&c);
        TICK(), hos_oot_coop_present(&c);
        CHECK(G.state == ST_OFF && !G.on && !G.bound && !G.looked && !rules_said && !scans);
        CHECK(hooks.msg == 2 && hooks.view == 1 && hooks.tick == 1 && hooks.remove == 1);   /* once, not per present */
        CHECK(guest_reads == off_reads && nsets == off_sets);
        CHECK(hooks.players == 1);   /* the other players' layer too: its own switch decides, co-op may come on later */
        CHECK(hooks.clock == 1);   /* the shared day and night's start too, once: its own rule and the room decide, not co-op being on */
        CHECK(!hooks.players_ticks);   /* (co-op off: no room to tell anything) */
        CHECK(hooks.world == 1);       /* the shared world's adapter too: the room's rule and the opt-out decide, co-op may come on later */
        CHECK(hooks.downed == 1);      /* down but not out's adapter too: its rules decide, co-op may come on later */
        /* the session's thread runs (co-op switched on in the tab) and calls back: sync is on, the settings said once */
        view.state = COOP_LEFT;
        if (hooks.view_fn) hooks.view_fn(&view, NULL), hooks.view_fn(&view, NULL);
        CHECK(G.state == ST_ON && G.on == 1 && rules_said == 1 && views == 2);
        TICK(), hos_oot_coop_present(&c);                        /* the first look: the save's clock appears */
        CHECK(!G.bound && G.loaded);
        CHECK(hooks.players_ticks == 1 && hooks.tick_loaded == 1 && !hooks.tick_open);   /* the layer hears the gate: loaded, not in play */
        CHECK(hooks.world_ticks == 1 && !hooks.world_open && !hooks.world_ends);        /* the shared world too: the gate is closed (not played yet), so it waits; nothing forgets */
        TICK(), hos_oot_coop_present(&c);
        CHECK(G.bound && scans == 1 && applies == 0);            /* the save in play is read; nothing is set while the event manager does not read (the chat's feed, the kit's give and the meter's give treat that as unsafe too) */
        CHECK(hooks.view == 1);
        CHECK(hooks.players_ticks == 2 && hooks.tick_loaded == 1 && hooks.tick_open == 1);
        CHECK(hooks.world_ticks == 2 && hooks.world_open == 1 && !hooks.world_ends);   /* ... and the open gate is told to it too */
        CHECK(!chat_safe); /* unknown event manager hides the feed */
        const uint64_t chat_holder = galloc(8), chat_events = galloc(112);
        st(0x84c9e090ULL, chat_holder, 8), st(chat_holder, chat_events, 8);
        TICK(), hos_oot_coop_present(&c);
        CHECK(chat_safe && scans == 2 && applies == 1);          /* no event: what the room has is set */
        st(chat_events + 104, 1, 8);
        TICK(), hos_oot_coop_present(&c);
        CHECK(!chat_safe); /* dialogue/cutscene hides it immediately, not after a pose timeout */
        CHECK(scans == 3 && applies == 1);                       /* and the room's values wait: read, not set */
        st(0x84c9e090ULL, 0, 8);
        TICK(), hos_oot_coop_present(&c);
        CHECK(!chat_safe);
        view.state = COOP_OFF;
        if (hooks.view_fn) hooks.view_fn(&view, NULL);
        const unsigned disabled_reads = guest_reads;
        hos_oot_coop_present(&c);
        CHECK(G.state == ST_OFF && !G.on && guest_reads == disabled_reads);
        view.state = COOP_LEFT;

        /* the options file's coop=1 alone, as the session reads it (host/coop.c coop_init) */
        FRESH(1);
        ini_coop = 1;
        TICK(), hos_oot_coop_present(&c);
        CHECK(G.state == ST_ON && G.on == 1 && rules_said == 1 && hooks.view == 1 && hooks.tick == 1 && hooks.players == 1);
        TICK(), hos_oot_coop_present(&c);
        CHECK(G.bound && scans == 1);
        /* the environment wins over the file, both ways */
        FRESH(1);
        ini_coop = 1, env_coop = "0";
        hos_oot_coop_present(&c);
        CHECK(G.state == ST_OFF && !G.on && hooks.view == 1);
        FRESH(1);
        env_coop = "1";
        hos_oot_coop_present(&c);
        CHECK(G.state == ST_ON && G.on == 1);

        /* switched on after the title screen came back: the title screen (Link's actor stays, its clock runs) cannot be
           told from play, so nothing is read until a save is loaded */
        FRESH(2);
        logat = 0, logbuf[0] = 0;
        hos_oot_coop_present(&c);
        if (hooks.view_fn) hooks.view_fn(&view, NULL);
        TICK(), hos_oot_coop_present(&c);
        TICK(), hos_oot_coop_present(&c);
        TICK(), hos_oot_coop_present(&c);
        CHECK(G.on == 1 && !G.bound && !G.loaded && !scans && strstr(logbuf, "switched on after the title screen came back") != NULL);
        clock += 5000, TICK(), hos_oot_coop_present(&c);         /* a save is loaded */
        CHECK(!G.bound && G.loaded);
        TICK(), hos_oot_coop_present(&c);
        CHECK(G.bound && scans == 1);

        /* the read-only probe alone: the table is read and logged, nothing is scanned or applied, sync stays off */
        FRESH(1);
        env_probe = "1";
        TICK(), hos_oot_coop_present(&c);
        TICK(), hos_oot_coop_present(&c);
        CHECK(G.state == ST_ON && !G.on && G.bound && probes == 1 && !scans && !applies && !rules_said && hooks.view == 1);
        FRESH(1);
        temporary_profile = 1, env_coop = "1";
        TICK(), hos_oot_coop_present(&c);
        TICK(), hos_oot_coop_present(&c);
        CHECK(!G.bound && !scans && !applies);
        CHECK(hooks.world_ends == 2 && !hooks.world_ticks);        /* a temporary copy never shares the world: each present is a hard stop, never the closed gate's tick */
        temporary_profile = 0;

        /* an event plays in this game (a cutscene, a conversation: the event manager's current event, the one convention of the chat's feed,
           the kit's give and the meter's): the room's values are read all the same and wait, are set the frame after it ends, and are set
           anyway after HOLD_SECONDS (EVENT_HOLD_MS in host/oot_coop.c: five minutes) of one event, once, with a line */
        enum { HOLD_SECONDS = 300 };
        FRESH(1);
        ini_coop = 1;
        const uint64_t hold_holder = galloc(8), hold_events = galloc(112);
        st(0x84c9e090ULL, hold_holder, 8), st(hold_holder, hold_events, 8), st(hold_events + 104, 0, 8);
        TICK(), hos_oot_coop_present(&c);                        /* switched on; the save's clock appears */
        TICK(), hos_oot_coop_present(&c);
        CHECK(G.bound && scans == 1 && applies == 1);            /* no event: set */
        TICK(), hos_oot_coop_present(&c);
        CHECK(scans == 2 && applies == 2);
        st(hold_events + 104, 1, 8);                             /* a cutscene starts */
        for (int i = 0; i < 5; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(scans == 7 && applies == 2);                       /* read every frame, set none */
        st(hold_events + 104, 0, 8);                             /* it ends: set at once, from that frame on */
        TICK(), hos_oot_coop_present(&c);
        CHECK(scans == 8 && applies == 3);
        TICK(), hos_oot_coop_present(&c);
        CHECK(scans == 9 && applies == 4);

        /* the cap: held for HOLD_SECONDS, then set while the event goes on (it stays released), held again for the next event */
        st(hold_events + 104, 1, 8);
        logat = 0, logbuf[0] = 0;
        const int a1 = applies;
        TICK(), hos_oot_coop_present(&c);
        for (int i = 1; i < HOLD_SECONDS; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a1 && !strstr(logbuf, "has played for"));     /* the 300th second of the event is not over yet */
        TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a1 + 1 && strstr(logbuf, "an event has played for 300 s: the room's values (0) are set now, while it plays"));
        TICK(), hos_oot_coop_present(&c);
        TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a1 + 3);                                /* released: every frame, as without an event */
        {
            unsigned lines = 0;
            for (const char *at = logbuf; (at = strstr(at, "has played for")) != NULL; at++) lines++;
            CHECK(lines == 1);
        }
        st(hold_events + 104, 0, 8);
        TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a1 + 4);
        st(hold_events + 104, 1, 8);                             /* the next event is held from the start again */
        for (int i = 0; i < 10; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a1 + 4);
        st(hold_events + 104, 0, 8);
        TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a1 + 5);

        /* the manager's current event is not readable (no holder, none in it): held like an event, and the cap frees it */
        st(0x84c9e090ULL, 0, 8);
        const int a2 = applies;
        for (int i = 0; i < 10; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a2);
        for (int i = 10; i < HOLD_SECONDS + 1; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(applies > a2);
        st(0x84c9e090ULL, hold_holder, 8);
        TICK(), hos_oot_coop_present(&c);

        /* the pause menu (the play clock stands) in the middle of an event closes the gate and ends the count: the cap is HOLD_SECONDS of play */
        st(hold_events + 104, 1, 8);
        const int a3 = applies;
        for (int i = 0; i < 200; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a3);
        now_ms += CLOCK_MS + 1000;                               /* a menu: no tick of the clock for a while */
        hos_oot_coop_present(&c);
        for (int i = 0; i < 2; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a3);
        for (int i = 0; i < HOLD_SECONDS - 10; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(applies == a3);                                    /* 500 s after the event began, but it began again when play did */
        for (int i = 0; i < 20; i++) TICK(), hos_oot_coop_present(&c);
        CHECK(applies > a3);
        st(hold_events + 104, 0, 8);
        TICK(), hos_oot_coop_present(&c);

        /* sync switched off, or the save unbound (the flags made anew), in the middle of an event ends the count the same way */
        for (int how = 0; how < 2; how++) {
            st(hold_events + 104, 1, 8);
            const int a4 = applies;
            for (int i = 0; i < 200; i++) TICK(), hos_oot_coop_present(&c);
            CHECK(applies == a4);
            if (how == 0) G.on = 0, TICK(), hos_oot_coop_present(&c), G.on = 1;
            else G.bound = 0, lock_held = 1, TICK(), hos_oot_coop_present(&c), lock_held = 0;   /* (the co-op thread has the engine: bound again next frame) */
            for (int i = 0; i < HOLD_SECONDS - 10; i++) TICK(), hos_oot_coop_present(&c);
            CHECK(applies == a4);
            for (int i = 0; i < 20; i++) TICK(), hos_oot_coop_present(&c);
            CHECK(applies > a4);
            st(hold_events + 104, 0, 8);
            TICK(), hos_oot_coop_present(&c);
        }

        /* the log, with an engine that owes this game a value (two real engines, both players accepted, both saves copied): the hold says
           how many values wait once, the end says it too, and the engine's value is taken only after it */
        {
            CoopSync *one, *two;
            pair_up(&one, &two);
            apply_engine = one, G.eng = one, taken = 0;
            logat = 0, logbuf[0] = 0;
            st(hold_events + 104, 1, 8);
            for (int i = 0; i < 5; i++) TICK(), hos_oot_coop_present(&c);
            CHECK(taken == 0 && strstr(logbuf, "coop: sync: an event is playing: the room's values (1) are set when it ends (at most 300 s)"));
            unsigned lines = 0;
            for (const char *at = logbuf; (at = strstr(at, "an event is playing")) != NULL; at++) lines++;
            CHECK(lines == 1);                                   /* said once per event */
            CHECK(!strstr(logbuf, "the event ended"));
            st(hold_events + 104, 0, 8);
            TICK(), hos_oot_coop_present(&c);
            CHECK(taken == 1 && strstr(logbuf, "coop: sync: the event ended after 5.0 s: the room's values (1) are set now"));
            const unsigned said = (unsigned)logat;
            st(hold_events + 104, 1, 8);                         /* a conversation with nothing waiting: no line either way */
            for (int i = 0; i < 3; i++) TICK(), hos_oot_coop_present(&c);
            st(hold_events + 104, 0, 8);
            TICK(), hos_oot_coop_present(&c);
            CHECK(logat == said);
            G.eng = NULL, apply_engine = NULL;
            coop_sync_free(one), coop_sync_free(two);
        }
#undef FRESH
#undef TICK
    }

#ifdef COOP_PLAYERS_GRACE_MS
    /* Manager disappearance is semantic loss, even if a clock stall was retaining bodies. */
    {
        const uint64_t holder = ld(GAMEDATA_SLOT, 8);
        G.state = ST_ON, G.on = G.bound = G.playing = 1;
        G.presence_play = COOP_PRESENCE_HELD;
        st(GAMEDATA_SLOT, 0, 8);
        const int world_ticks = hooks.world_ticks, world_ends = hooks.world_ends;
        hos_oot_coop_present(&c);
        CHECK(!G.playing && !G.bound && G.presence_play == COOP_PRESENCE_CLOSED);
        CHECK(!hooks.tick_loaded && !hooks.tick_open);
        CHECK(hooks.world_ends == world_ends + 1 && hooks.world_ticks == world_ticks);   /* no save is loaded: the shared world forgets at once (a hard stop, not the closed gate's wait) */
        st(GAMEDATA_SLOT, holder, 8);
    }
#endif

    check_boss_sets(&c);
    check_boss_proof_is_not_a_scene();
    check_guard_flags(&c);
    check_skipped_scene(&c);
    check_consent_publication();
    check_consent_keep_publication();
    check_consent_relax_publication();
    check_ticket_try();
    check_accept_log(COOP_ROOM_COOP);
    check_accept_log(COOP_ROOM_PVP_SETUP);
    check_hud_refresh(&c);
    check_chests(&c);
    check_gate_reason(&c);
    if (failures) {
        fprintf(stderr, "%d checks failed; the log:\n%s", failures, logbuf);
        return 1;
    }
    printf("PASS: the classification of a made-up flag table (%d flags, %d pools), the apply rules, the Int ring, the game's "
           "routines called with the registers kept, the check against the getter, the gate, independent area/total clocks, "
           "renewed acceptance and copies for real loads, and the switch (the start, options, session callback)\n", G.nflags, G.npools);
    return 0;
}
