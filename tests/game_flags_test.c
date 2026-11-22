/* The game's flags (host/game/flags.c) over a GameDataMgr made up here, in two bounded windows of guest memory (the
   singleton slots and a heap; every address outside them reads as unmapped). tests/test_game_flags.py builds it with a
   hos.h of its own (game/../hos.h) and runs it. No flag name, value or layout is taken from a dump: the layout is the
   one flags.c declares, the names are made up or the few the host names in its source. */
#include "hos.h"
#include "hos_mem_part.h"
#include "game/flags.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

unsigned char slots[0x100000], heap[0x100000];
int marks;
void (*range_hook)(uint64_t a, uint64_t n);

static void *at(uint64_t a, uint64_t n) { void *p = hos_guest_range(a, n); CHECK(p); return p; }
static void w64(uint64_t a, uint64_t v) { memcpy(at(a, 8), &v, 8); }
static void w32(uint64_t a, uint32_t v) { memcpy(at(a, 4), &v, 4); }
static void w8(uint64_t a, uint8_t v) { memcpy(at(a, 1), &v, 1); }
static uint8_t r8(uint64_t a) { return *(uint8_t *)at(a, 1); }
static uint64_t r64(uint64_t a) { uint64_t v; memcpy(&v, at(a, 8), 8); return v; }
static uint32_t r32(uint64_t a) { uint32_t v; memcpy(&v, at(a, 4), 4); return v; }
static uint64_t heap_next = HEAP + 0x1000;
static uint64_t alloc(uint64_t n) {
    const uint64_t a = heap_next;
    heap_next += (n + 15) & ~15ull;
    CHECK(heap_next < HEAP + sizeof heap);
    return a;
}
static uint64_t text(const char *s) {
    const uint64_t a = alloc(64);
    memcpy(at(a, strlen(s) + 1), s, strlen(s) + 1);
    return a;
}
/* a slot rewritten between game_flag_slot's two reads of it: at its second read, its entry made another */
static uint64_t torn_at;
static int torn_reads;
static void torn_hook(uint64_t a, uint64_t n) {
    if (a != torn_at || n != 8 || ++torn_reads != 2) return;
    range_hook = NULL;
    w32(a + 4, r32(a + 4) ? 0 : 1);
    range_hook = torn_hook;
}
static uint32_t H(const char *s) { return game_flag_hash(s, strlen(s)); }

/* a container of size slots in mgr, and a flag in it: the address of its value */
static void container(uint64_t mgr, int kind, uint32_t size) {
    const uint64_t b = mgr + game_flag_layout[kind].at;
    w64(b + 16, alloc((uint64_t)game_flag_layout[kind].stride * size));
    w64(b + 24, alloc(8ull * size));
    w32(b + 36, size);
    w32(b + 8, 0);
}
static uint64_t flag(uint64_t mgr, int kind, uint32_t hash) {
    const uint64_t b = mgr + game_flag_layout[kind].at, table = r64(b + 24);
    const uint32_t size = r32(b + 36), count = r32(b + 8);
    CHECK(hash && count < size);
    uint32_t slot = hash % size;
    while (r32(table + slot * 8ull)) slot = (slot + 1) % size;
    w32(table + slot * 8ull, hash);
    w32(table + slot * 8ull + 4, count);
    w32(b + 8, count + 1);
    return r64(b + 16) + (uint64_t)count * game_flag_layout[kind].stride + game_flag_layout[kind].value;
}

static void hash_case(void) {
    /* (MurmurHash3 x86 32, seed 0: the reference vectors, and names the host's source gives with their hashes) */
    CHECK(game_flag_hash("", 0) == 0);
    CHECK(H("a") == 0x3c2569b2u && H("ab") == 0x9bbfd75fu && H("abc") == 0xb3dd93fau);
    CHECK(H("PlayerStatus.Life") == 0x31ab5580u);
    CHECK(H("OptionData.VoiceLanguage") == 0xa2dcdc9du);
    CHECK(H("Sequence_CurrentBanc") == 0x1d6189dau && H("Sequence_IsChildhood") == 0xcea220d3u);
    CHECK(H("Sequence_IsLoadingBanc") == 0xef2b60c2u && H("MapIconDeactivateByAreaActor") == 0x9a4dd779u);
    CHECK(H("IsGet.Item_Melody_ZeldaLullaby") == 0x01c20002u);
    puts("PASS: the flags' hash is MurmurHash3 x86 32 with seed 0");
}

static void read_case(void) {
    CHECK(game_flags_mgr() == 0);   /* (no GameDataMgr yet) */
    const uint64_t mgr = alloc(0x1000), holder = alloc(16);
    w64(GAME_FLAGS_SLOT, holder), w64(holder, mgr);
    CHECK(game_flags_mgr() == mgr);
    for (int k = 0; k < GAME_FLAG_KINDS; k++) container(mgr, k, 16);
    int b;
    int64_t v;
    float f;
    char t[80];
    /* Bool: the byte as it is for a number, its low bit for a bool */
    const uint64_t child = flag(mgr, GAME_FLAG_BOOL, H("Sequence_IsChildhood"));
    w8(child, 1);
    CHECK(game_flag_bool(mgr, H("Sequence_IsChildhood"), &b) && b == 1);
    w8(child, 2);
    CHECK(game_flag_number(mgr, GAME_FLAG_BOOL, H("Sequence_IsChildhood"), &v) && v == 2);
    CHECK(game_flag_bool(mgr, H("Sequence_IsChildhood"), &b) && b == 0);
    /* collisions: three hashes on one slot, walked on past the table's end (15, then 0 and 1) */
    const uint32_t c1 = 15, c2 = 15 + 16, c3 = 15 + 32;
    w8(flag(mgr, GAME_FLAG_BOOL, c1), 1), w8(flag(mgr, GAME_FLAG_BOOL, c2), 0), w8(flag(mgr, GAME_FLAG_BOOL, c3), 1);
    CHECK(game_flag_bool(mgr, c1, &b) && b == 1 && game_flag_bool(mgr, c2, &b) && b == 0 && game_flag_bool(mgr, c3, &b) && b == 1);
    CHECK(!game_flag_bool(mgr, 15 + 48, &b));   /* (the walk ends at an empty slot) */
    CHECK(!game_flag_bool(mgr, 0, &b));          /* (0 is no flag's hash) */
    CHECK(!game_flag_number(mgr, GAME_FLAG_INT, H("Sequence_IsChildhood"), &v));   /* (another container) */
    /* Int signed, UInt and Enum unsigned */
    w32(flag(mgr, GAME_FLAG_INT, H("Test.Negative")), (uint32_t)-3);
    CHECK(game_flag_number(mgr, GAME_FLAG_INT, H("Test.Negative"), &v) && v == -3);
    w32(flag(mgr, GAME_FLAG_UINT, H("Test.Unsigned")), 3000000000u);
    CHECK(game_flag_number(mgr, GAME_FLAG_UINT, H("Test.Unsigned"), &v) && v == 3000000000ll);
    w32(flag(mgr, GAME_FLAG_ENUM, H("Test.Enum")), 0xdeadbeefu);
    CHECK(game_flag_number(mgr, GAME_FLAG_ENUM, H("Test.Enum"), &v) && v == 0xdeadbeefll);
    CHECK(!game_flag_number(mgr, GAME_FLAG_FLOAT, H("Test.Enum"), &v) && !game_flag_number(mgr, GAME_FLAG_TEXT, H("Test.Enum"), &v));
    /* Float: finite only */
    const uint64_t rot = flag(mgr, GAME_FLAG_FLOAT, H("Test.Float"));
    const float minus = -71.5f, nan = NAN;
    memcpy(at(rot, 4), &minus, 4);
    CHECK(game_flag_float(mgr, H("Test.Float"), &f) && f == -71.5f);
    memcpy(at(rot, 4), &nan, 4);
    CHECK(!game_flag_float(mgr, H("Test.Float"), &f));
    /* String64: through its pointer, at most 64 bytes, always ended; an unreadable pointer is none, with "" */
    const uint64_t map = flag(mgr, GAME_FLAG_TEXT, H("Sequence_CurrentBanc"));
    w64(map, text("KokiriForest_Child"));
    CHECK(game_flag_text(mgr, H("Sequence_CurrentBanc"), t, sizeof t) && !strcmp(t, "KokiriForest_Child"));
    CHECK(game_flag_text(mgr, H("Sequence_CurrentBanc"), t, 8) && !strcmp(t, "KokiriF"));
    char long_text[70];
    memset(long_text, 'x', 69), long_text[69] = 0;
    const uint64_t far = alloc(80);
    memcpy(at(far, 70), long_text, 70);
    w64(map, far);
    CHECK(game_flag_text(mgr, H("Sequence_CurrentBanc"), t, sizeof t) && strlen(t) == 63);
    w64(map, 0x7000000000ull);
    CHECK(!game_flag_text(mgr, H("Sequence_CurrentBanc"), t, sizeof t) && !t[0]);
    w64(map, HEAP + sizeof heap - 8);   /* (64 bytes would run past the window) */
    CHECK(!game_flag_text(mgr, H("Sequence_CurrentBanc"), t, sizeof t) && !t[0]);
    CHECK(!game_flag_text(mgr, H("Sequence_CurrentBanc"), t, 0));
    /* an entry past the count, a size past the cap, a table out of the window, no GameDataMgr: no flag, no fault */
    const uint64_t box = mgr + game_flag_layout[GAME_FLAG_INT].at;
    const uint32_t count = r32(box + 8);
    w32(box + 8, 0);
    CHECK(!game_flag_number(mgr, GAME_FLAG_INT, H("Test.Negative"), &v));
    w32(box + 8, count);
    w32(box + 36, (1u << 22) + 1);
    CHECK(!game_flag_number(mgr, GAME_FLAG_INT, H("Test.Negative"), &v));
    w32(box + 36, 16);
    const uint64_t table = r64(box + 24);
    w64(box + 24, 0x7000000000ull);
    CHECK(!game_flag_number(mgr, GAME_FLAG_INT, H("Test.Negative"), &v));
    w64(box + 24, table);
    CHECK(game_flag_number(mgr, GAME_FLAG_INT, H("Test.Negative"), &v) && v == -3);
    CHECK(!game_flag_number(0, GAME_FLAG_INT, H("Test.Negative"), &v) && !game_flag_entry(mgr, GAME_FLAG_KINDS, 1) &&
          !game_flag_entry(mgr, -1, 1));
    puts("PASS: Bool, Int, UInt, Enum, Float and String64 flags read by hash, collisions walked; anything out of bounds is none");

    /* the write: the live byte, marked written; none for a flag that is not there */
    marks = 0;
    CHECK(game_flag_set_bool(mgr, H("Sequence_IsChildhood"), 7) && r8(child) == 1 && marks == 1);
    CHECK(game_flag_set_bool(mgr, H("Sequence_IsChildhood"), 0) && r8(child) == 0 && marks == 2);
    CHECK(!game_flag_set_bool(mgr, H("No.Such"), 1) && marks == 2);
    puts("PASS: a Bool written is its live byte, 0 or 1, marked written for the GPU's mirror; a missing flag is not written");

    /* Bool64bitKey: by a 64-bit id, the place it was found kept */
    const uint64_t list = alloc(16 * 3);
    w32(mgr + 0xc58, 3), w64(mgr + 0xc58 + 8, list);
    for (int i = 0; i < 3; i++) w64(list + 16 * i, 0x1111000000000000ull + (uint64_t)i), w8(list + 16 * i + 12, (uint8_t)(i & 1));
    int found = -1;
    CHECK(game_flag_bool64(mgr, 0x1111000000000001ull, &found) == 1 && found == 1);
    CHECK(game_flag_bool64(mgr, 0x1111000000000001ull, &found) == 1 && found == 1);
    found = -1;
    CHECK(game_flag_bool64(mgr, 0x1111000000000002ull, &found) == 0 && found == 2);
    found = 2;   /* (a stale place: searched again) */
    CHECK(game_flag_bool64(mgr, 0x1111000000000001ull, &found) == 1 && found == 1);
    CHECK(game_flag_bool64(mgr, 0x2222ull, &found) == -1);
    w32(mgr + 0xc58, (1u << 20) + 1);
    CHECK(game_flag_bool64(mgr, 0x1111000000000001ull, &found) == -1);
    CHECK(game_flag_bool64(0, 1, &found) == -1);
    w32(mgr + 0xc58, 3);
    puts("PASS: a Bool64bitKey flag by its id: 1, 0, or -1 when not known; the place kept, a stale one searched again");

    /* a table's header and its slots, as the changes scan reads them */
    GameFlagTable h;
    CHECK(game_flag_table(mgr, GAME_FLAG_BOOL, &h) && h.size == 16 && h.count == 4);
    uint32_t key, value, flags_seen = 0;
    for (uint32_t s = 0; s < h.size; s++) {
        const int got = game_flag_slot(&h, GAME_FLAG_BOOL, s, &key, &value);
        CHECK(got >= 0);
        if (!got) CHECK(!key && !value);
        else {
            flags_seen++;
            CHECK(key && game_flag_bool(mgr, key, &b) && (uint32_t)b == (value & 1));
        }
    }
    CHECK(flags_seen == 4);
    CHECK(game_flag_slot(&h, GAME_FLAG_BOOL, 16, &key, &value) == -1);   /* (past the size) */
    {   /* (a slot rewritten while it is read: the pair read again differs, so the value may be another entry's) */
        uint32_t s = 0;
        while (s < h.size && game_flag_slot(&h, GAME_FLAG_BOOL, s, &key, &value) != 1) s++;
        CHECK(s < h.size);
        const uint32_t entry = r32(h.table + s * 8ull + 4);
        torn_at = h.table + s * 8ull, torn_reads = 0, range_hook = torn_hook;
        CHECK(game_flag_slot(&h, GAME_FLAG_BOOL, s, &key, &value) == -1 && !key && !value);
        range_hook = NULL;
        CHECK(torn_reads == 2);
        w32(h.table + s * 8ull + 4, entry);
        CHECK(game_flag_slot(&h, GAME_FLAG_BOOL, s, &key, &value) == 1);
    }
    w32(h.table + 15 * 8 + 4, 99);   /* (an entry past the count) */
    CHECK(game_flag_slot(&h, GAME_FLAG_BOOL, 15, &key, &value) == -1);
    const uint64_t bbox = mgr + game_flag_layout[GAME_FLAG_BOOL].at;
    w32(bbox + 8, 17);   /* (more entries than slots) */
    CHECK(!game_flag_table(mgr, GAME_FLAG_BOOL, &h));
    w32(bbox + 8, 4);
    w32(bbox + 36, 1u << 22);   /* (within the cap, but the table is not that big in the window) */
    CHECK(!game_flag_table(mgr, GAME_FLAG_BOOL, &h));
    CHECK(!game_flag_table(0, GAME_FLAG_BOOL, &h));
    puts("PASS: a container's header is checked whole; its slots read as a flag, empty, or unreadable");
}

/* A header read mid-change (or not a container): its entries near the top of the address space and its count all ones, so
   that an entry's address, entries + index * stride + the value's offset, wraps around 2^64 to a byte of the heap. The
   entries are not in the guest window, so there is no flag: nothing read there, nothing written */
static void wrap_case(void) {
    const uint64_t mgr = alloc(0x1000);
    for (int k = 0; k < GAME_FLAG_KINDS; k++) container(mgr, k, 16);
    const uint64_t victim = alloc(64);
    w8(victim, 1), w32(victim + 8, 0x1234);
    const uint32_t index = 0x0b000000u;   /* (index * stride past the victim's address: the sum wraps) */
    for (int k = GAME_FLAG_BOOL; k <= GAME_FLAG_INT; k++) {
        const uint64_t box = mgr + game_flag_layout[k].at, table = r64(box + 24), stride = game_flag_layout[k].stride;
        const uint64_t aim = k == GAME_FLAG_BOOL ? victim : victim + 8;
        const uint64_t entries = aim - game_flag_layout[k].value - (uint64_t)index * stride;   /* (mod 2^64) */
        CHECK(entries >= (1ull << 63));
        const uint32_t hash = H(k == GAME_FLAG_BOOL ? "Test.WrappedBool" : "Test.WrappedInt");
        w64(box + 16, entries), w32(box + 8, 0xffffffffu);
        w32(table + (hash % 16) * 8ull, hash), w32(table + (hash % 16) * 8ull + 4, index);
    }
    int b = -1;
    int64_t v = 0;
    marks = 0;
    CHECK(!game_flag_entry(mgr, GAME_FLAG_BOOL, H("Test.WrappedBool")));
    CHECK(!game_flag_bool(mgr, H("Test.WrappedBool"), &b) && b == -1);
    CHECK(!game_flag_number(mgr, GAME_FLAG_INT, H("Test.WrappedInt"), &v) && v == 0);
    CHECK(!game_flag_set_bool(mgr, H("Test.WrappedBool"), 0) && r8(victim) == 1);
    CHECK(!game_flag_set_int(mgr, H("Test.WrappedInt"), 7) && r32(victim + 8) == 0x1234 && marks == 0);
    puts("PASS: an entry whose address would wrap past 2^64 is no flag: not read, not written");
}

/* Pages with nothing behind them (Windows: decommitted, given back by the game, or reserved and never touched), as the
   host's kernel copy sees them (host/hos_mem_part.h hos_mem_copy_out and hos_mem_copy_in: 0, nothing copied). This
   check's hos.h says the build has such pages (HOS_GUEST_PAGES_GIVEN_BACK), as host/hos.h does on Windows */
static uint64_t gone_lo, gone_hi;   /* ([lo, hi): no memory behind it) */
static int copies, copies_in;   /* (every copy through the kernel's; those into guest memory) */
static int backed(uint64_t a, uint64_t n) { return a + n <= gone_lo || a >= gone_hi; }
int hos_mem_copy_out(uint64_t a, void *dst, uint64_t n) {
    copies++;
    const void *p = hos_guest_range(a, n);
    if (!p || !backed(a, n)) return 0;
    memcpy(dst, p, (size_t)n);
    return 1;
}
int hos_mem_copy_in(uint64_t a, const void *src, uint64_t n) {
    copies++, copies_in++;
    void *p = hos_guest_range(a, n);
    if (!p || !backed(a, n)) return 0;
    memcpy(p, src, (size_t)n);
    HOS_WRITTEN(p, n);
    return 1;
}
/* (host/hos_mem.c's parts, as this check's memory has them: the slots the image's data, the heap the heap but for a page
   made read-only, [ro_lo, ro_hi), the image's read-only data a stray pointer can land in) */
static uint64_t ro_lo, ro_hi;
int hos_mem_part(uint64_t a, uint64_t n) {
    if (!n || a + n < a) return HOS_MEM_PART_NONE;
    if (a >= SLOTS && a + n <= SLOTS + sizeof slots) return HOS_MEM_PART_DATA;
    if (a >= HEAP && a + n <= HEAP + sizeof heap) {
        if (a < ro_hi && a + n > ro_lo) return a >= ro_lo && a + n <= ro_hi ? HOS_MEM_PART_READ_ONLY : HOS_MEM_PART_NONE;
        return HOS_MEM_PART_HEAP;
    }
    return HOS_MEM_PART_NONE;
}
static uint64_t page_alloc(uint64_t n) {   /* (pages of their own, so one can be given back alone) */
    heap_next = (heap_next + 0xfff) & ~0xfffull;
    const uint64_t a = alloc((n + 0xfff) & ~0xfffull);
    return a;
}

/* A flag read or written by its name while the page under it is given back (an actor gone mid-poll, a save loading): no
   flag, nothing written, never a fault; through the kernel copy, not a plain one */
static void backing_case(void) {
    const uint64_t mgr = page_alloc(0x1000);
    const uint64_t b = mgr + game_flag_layout[GAME_FLAG_BOOL].at, i = mgr + game_flag_layout[GAME_FLAG_INT].at;
    const uint64_t bool_entries = page_alloc(0x1000), int_entries = page_alloc(0x1000), tables = page_alloc(0x1000);
    w64(b + 16, bool_entries), w64(b + 24, tables), w32(b + 36, 16), w32(b + 8, 0);
    w64(i + 16, int_entries), w64(i + 24, tables + 0x800), w32(i + 36, 16), w32(i + 8, 0);
    const uint64_t on = flag(mgr, GAME_FLAG_BOOL, H("Test.GoneBool")), n = flag(mgr, GAME_FLAG_INT, H("Test.GoneInt"));
    w8(on, 1), w32(n, 77);
    const uint64_t list = page_alloc(0x1000);
    w32(mgr + 0xc58, 2), w64(mgr + 0xc58 + 8, list);
    w64(list, 0x5555ull), w8(list + 12, 1), w64(list + 16, 0x6666ull), w8(list + 16 + 12, 1);
    int v = -1, found = -1;
    int64_t x = 0;
    copies = 0;
    CHECK(game_flag_bool(mgr, H("Test.GoneBool"), &v) && v == 1 && game_flag_number(mgr, GAME_FLAG_INT, H("Test.GoneInt"), &x) &&
          x == 77 && game_flag_bool64(mgr, 0x6666ull, &found) == 1);
    CHECK(copies > 0);   /* (read through the kernel copy) */
    marks = 0;
    gone_lo = bool_entries, gone_hi = bool_entries + 0x1000;   /* (the Bools' entries given back) */
    v = -1;
    CHECK(!game_flag_bool(mgr, H("Test.GoneBool"), &v) && v == -1);
    CHECK(!game_flag_set_bool(mgr, H("Test.GoneBool"), 0) && r8(on) == 1 && marks == 0);
    CHECK(game_flag_number(mgr, GAME_FLAG_INT, H("Test.GoneInt"), &x) && x == 77);   /* (another page: still read) */
    gone_lo = int_entries, gone_hi = int_entries + 0x1000;
    CHECK(!game_flag_number(mgr, GAME_FLAG_INT, H("Test.GoneInt"), &x));
    CHECK(!game_flag_set_int(mgr, H("Test.GoneInt"), 5) && r32(n) == 77 && marks == 0);
    gone_lo = tables, gone_hi = tables + 0x1000;   /* (the hash tables) */
    CHECK(!game_flag_entry(mgr, GAME_FLAG_BOOL, H("Test.GoneBool")) && !game_flag_entry(mgr, GAME_FLAG_INT, H("Test.GoneInt")));
    gone_lo = mgr, gone_hi = mgr + 0x1000;   /* (GameDataMgr's own page: the containers' headers) */
    CHECK(!game_flag_bool(mgr, H("Test.GoneBool"), &v) && game_flag_bool64(mgr, 0x6666ull, &found) == -1);
    gone_lo = list, gone_hi = list + 0x1000;   /* (the Bool64bitKey list) */
    found = -1;
    CHECK(game_flag_bool64(mgr, 0x6666ull, &found) == -1 && game_flag_bool64(mgr, 0x5555ull, &found) == -1);
    gone_lo = gone_hi = 0;
    CHECK(game_flag_bool(mgr, H("Test.GoneBool"), &v) && v == 1 && game_flag_set_int(mgr, H("Test.GoneInt"), 5) && r32(n) == 5);
    puts("PASS: a flag on a page given back is no flag, read or written by name, through the kernel copy");
}

/* A flag entry whose pointer lands in read-only memory (a torn or stale table: the image's read-only data, its code). The
   kernel's copy on Windows (WriteProcessMemory) makes such a page writable for the write, where a plain store would have
   been refused: a write by name goes only to the game's data, its heap or a region it mapped, and is not made elsewhere.
   A read there is still a read */
static void read_only_case(void) {
    const uint64_t mgr = page_alloc(0x1000);
    const uint64_t b = mgr + game_flag_layout[GAME_FLAG_BOOL].at, i = mgr + game_flag_layout[GAME_FLAG_INT].at;
    const uint64_t bool_entries = page_alloc(0x1000), int_entries = page_alloc(0x1000), tables = page_alloc(0x1000);
    w64(b + 16, bool_entries), w64(b + 24, tables), w32(b + 36, 16), w32(b + 8, 0);
    w64(i + 16, int_entries), w64(i + 24, tables + 0x800), w32(i + 36, 16), w32(i + 8, 0);
    const uint64_t on = flag(mgr, GAME_FLAG_BOOL, H("Test.ReadOnlyBool")), n = flag(mgr, GAME_FLAG_INT, H("Test.ReadOnlyInt"));
    w8(on, 1), w32(n, 77);
    int v = -1;
    int64_t x = 0;
    ro_lo = bool_entries, ro_hi = int_entries + 0x1000;   /* (both flags' values on pages made read-only) */
    marks = 0, copies_in = 0;
    CHECK(game_flag_bool(mgr, H("Test.ReadOnlyBool"), &v) && v == 1);   /* (read: as before) */
    CHECK(game_flag_number(mgr, GAME_FLAG_INT, H("Test.ReadOnlyInt"), &x) && x == 77);
    CHECK(!game_flag_set_bool(mgr, H("Test.ReadOnlyBool"), 0) && r8(on) == 1);
    CHECK(!game_flag_set_int(mgr, H("Test.ReadOnlyInt"), 5) && r32(n) == 77);
    CHECK(copies_in == 0 && marks == 0);   /* (no copy into it was asked for) */
    ro_lo = int_entries, ro_hi = int_entries + 0x1000;   /* (the Bools' page the heap again: written) */
    CHECK(game_flag_set_bool(mgr, H("Test.ReadOnlyBool"), 0) && r8(on) == 0 && copies_in == 1);
    CHECK(!game_flag_set_int(mgr, H("Test.ReadOnlyInt"), 5) && r32(n) == 77);
    ro_lo = ro_hi = 0;
    CHECK(game_flag_set_int(mgr, H("Test.ReadOnlyInt"), 5) && r32(n) == 5);
    puts("PASS: a flag on a read-only page is read, and not written by name (the kernel's copy would have written it)");
}

int main(void) {
    hash_case();
    read_case();
    wrap_case();
    backing_case();
    read_only_case();
    return 0;
}
