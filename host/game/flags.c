/* The game's flags (flags.h): GameDataMgr's typed containers, read from guest memory with every access bounded.

   The one reader of them: the Debug tab's tools and the map line (host/hos_main.c), the control bridge's samples and
   their changes scan (host/oot_state_tap.c), the boss heart containers (host/oot_heart_containers.c) and the Voice
   Language option (host/oot_voice.c) all come here, and so do script mods' writes (host/modapi/writes.c: Int flags here,
   switches through the game's setter in flag_set.c). Before, hos_main.c called the game's own getters (f_8022d9c0 for a
   Bool, f_80cd0ea0 for a String64) from Link's update, with a second copy of the layout for its writes, and
   oot_voice.c walked the Enum container a third way: f_8022d9c0 reads the Bool entries as this does (+24 entries, +16
   their count, +32 the table, +44 its size, the value at +22), and the String64 getter hands back the entry's text pointer
   (+0x68), which this reads. tests/test_game_flags.py checks the reads on a synthetic GameDataMgr. */
#include "../hos.h"
#include "flags.h"
#ifdef HOS_GUEST_PAGES_GIVEN_BACK
#include "../hos_mem_part.h"   /* (a write by name only where the game writes: flag_put) */
#endif
#include <math.h>
#include <string.h>

const GameFlagLayout game_flag_layout[GAME_FLAG_KINDS] = {
    {0x008, 0x18, 0x16}, {0x0c8, 0x28, 0x1c}, {0x188, 0x28, 0x1c}, {0x248, 0x38, 0x1c}, {0x608, 0x108, 0x68}, {0x788, 0x28, 0x1c}};

#define FLAG_TABLE_MAX (1u << 22)   /* (slots: a larger size is a header read mid-change, or not a table) */
#define FLAG_BOOL64 0xc58u

/* (flags.h) A plain copy: the engine's walks of the game's live records (the actor list, the player, the state; flags.c's
   changes scan below) read memory the game keeps in use while it lists it, thousands of reads a frame, where a kernel
   copy's system call each would cost milliseconds. A flag read or written by its name takes flag_get and flag_put */
int game_peek(uint64_t a, void *dst, size_t n) {
    return game_peek_at(a, 0, dst, n);
}
void *game_guest_at(uint64_t base, uint64_t off, size_t n) {
    if (off > UINT64_MAX - base) return NULL;   /* (base + off would wrap: never p + off <= end, which wraps too) */
    return base + off >= 0x100000 ? hos_guest_range(base + off, n) : NULL;
}
int game_peek_at(uint64_t base, uint64_t off, void *dst, size_t n) {
    const void *p = game_guest_at(base, off, n);
    if (!p) return 0;
    memcpy(dst, p, n);
    return 1;
}

/* A flag by its name (game_flags_mgr, game_flag_entry and the reads and writes on it, Bool64bitKey): the n bytes at
   base + off, checked as game_peek_at checks them, then copied through the kernel's copy where the build's guest pages can
   be given back (host/hos.h HOS_GUEST_PAGES_GIVEN_BACK, Windows: host/hos_mem_part.h hos_mem_copy_out and hos_mem_copy_in,
   which commit nothing and fail rather than fault on a page decommitted before or during the copy). A page the game gave
   back under a mod's poll (an actor gone, a save loading) is then no flag, and a write there is not made. About three
   copies a flag (its container's header in one, a probe or two of its table, its value), each a system call on Windows
   of about a microsecond: a mod polling 100 flags a frame is some 300 of them, well under a millisecond. Elsewhere the
   window is mapped whole (Linux: a page given back reads as zeros), and the copy is game_peek_at's */
static int flag_get(uint64_t base, uint64_t off, void *dst, size_t n) {
#ifdef HOS_GUEST_PAGES_GIVEN_BACK
    return game_guest_at(base, off, n) && hos_mem_copy_out(base + off, dst, n);
#else
    return game_peek_at(base, off, dst, n);
#endif
}
static int flag_put(uint64_t base, uint64_t off, const void *src, size_t n) {
    void *const p = game_guest_at(base, off, n);
    if (!p) return 0;
#ifdef HOS_GUEST_PAGES_GIVEN_BACK
    /* (the kernel's copy makes a read-only page writable for its write, where a plain store is refused: only the game's
       data, its heap or a region it mapped is written, never its code or read-only data a stray entry points into) */
    const int part = hos_mem_part(base + off, n);
    if (part != HOS_MEM_PART_DATA && part != HOS_MEM_PART_HEAP && part != HOS_MEM_PART_REGION) return 0;
    return hos_mem_copy_in(base + off, src, n);   /* (marked written there; an aligned Int is one copy, not promised one store) */
#else
    if (n == 4 && !((uintptr_t)p & 3)) {   /* (one store: a reader sees old or new) */
        uint32_t v;
        memcpy(&v, src, 4);
        __atomic_store_n((uint32_t *)p, v, __ATOMIC_RELAXED);
    } else {
        memcpy(p, src, n);
    }
    HOS_WRITTEN(p, n);
    return 1;
#endif
}
static uint64_t flag_u64(uint64_t a) {
    uint64_t v = 0;
    return flag_get(a, 0, &v, 8) ? v : 0;
}

uint32_t game_flag_hash(const char *s, size_t n) {
    uint32_t h = 0, k;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        k = (uint32_t)(unsigned char)s[i] | (uint32_t)(unsigned char)s[i + 1] << 8 | (uint32_t)(unsigned char)s[i + 2] << 16 |
            (uint32_t)(unsigned char)s[i + 3] << 24;
        k *= 0xcc9e2d51u, k = k << 15 | k >> 17, k *= 0x1b873593u;
        h ^= k, h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
    }
    k = 0;
    switch (n & 3) {
    case 3: k ^= (uint32_t)(unsigned char)s[i + 2] << 16; /* fall through */
    case 2: k ^= (uint32_t)(unsigned char)s[i + 1] << 8; /* fall through */
    case 1: k ^= (uint32_t)(unsigned char)s[i]; k *= 0xcc9e2d51u, k = k << 15 | k >> 17, k *= 0x1b873593u, h ^= k;
    }
    h ^= (uint32_t)n;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

uint64_t game_flags_mgr(void) { return flag_u64(flag_u64(GAME_FLAGS_SLOT)); }

/* (every address below is a pointer read from the game plus an offset, checked by game_peek_at or game_guest_at before it
   is used: a torn header's pointer near 2^64 would otherwise wrap around to another place in the window). A container's
   header, its +8 to +40: the count, the entries, the table and the table's size; by name (flag_get) in one copy */
static int flag_header(uint64_t mgr, int kind, int by_name, uint64_t *entries, uint64_t *table, uint32_t *count,
                       uint32_t *size) {
    uint8_t h[32];
    *entries = *table = 0, *count = *size = 0;
    if (!(by_name ? flag_get : game_peek_at)(mgr, game_flag_layout[kind].at + 8, h, sizeof h)) return 0;
    memcpy(count, h, 4), memcpy(entries, h + 8, 8), memcpy(table, h + 16, 8), memcpy(size, h + 28, 4);
    return 1;
}

uint64_t game_flag_entry(uint64_t mgr, int kind, uint32_t hash) {
    if (!mgr || kind < 0 || kind >= GAME_FLAG_KINDS) return 0;
    uint64_t entries, table;
    uint32_t count, size;
    if (!flag_header(mgr, kind, 1, &entries, &table, &count, &size)) return 0;
    if (!entries || !table || !size || size > FLAG_TABLE_MAX || !hash) return 0;
    const uint64_t stride = game_flag_layout[kind].stride;
    for (uint32_t probe = 0, slot = hash % size; probe < size; probe++, slot = slot + 1 == size ? 0 : slot + 1) {
        uint32_t pair[2];
        if (!flag_get(table, slot * 8ULL, pair, sizeof pair) || !pair[0]) return 0;
        if (pair[0] != hash) continue;
        if (pair[1] >= count) return 0;
        /* (the whole entry in the window: its address and every value's offset in it, which is less than the stride, do
           not wrap) */
        const uint64_t off = (uint64_t)pair[1] * stride;
        return game_guest_at(entries, off, stride) ? entries + off : 0;
    }
    return 0;
}

int game_flag_number(uint64_t mgr, int kind, uint32_t hash, int64_t *v) {
    if (kind == GAME_FLAG_FLOAT || kind == GAME_FLAG_TEXT) return 0;
    const uint64_t e = game_flag_entry(mgr, kind, hash);
    if (!e) return 0;
    const uint64_t at = game_flag_layout[kind].value;
    uint8_t b;
    uint32_t u;
    if (kind == GAME_FLAG_BOOL) return flag_get(e, at, &b, 1) && (*v = b, 1);
    if (!flag_get(e, at, &u, 4)) return 0;
    *v = kind == GAME_FLAG_INT ? (int64_t)(int32_t)u : (int64_t)u;
    return 1;
}

int game_flag_bool(uint64_t mgr, uint32_t hash, int *value) {
    int64_t v;
    if (!game_flag_number(mgr, GAME_FLAG_BOOL, hash, &v)) return 0;
    *value = (int)(v & 1);
    return 1;
}

int game_flag_float(uint64_t mgr, uint32_t hash, float *f) {
    const uint64_t e = game_flag_entry(mgr, GAME_FLAG_FLOAT, hash);
    return e && flag_get(e, game_flag_layout[GAME_FLAG_FLOAT].value, f, 4) && isfinite(*f);
}

int game_flag_text(uint64_t mgr, uint32_t hash, char *buf, size_t size) {
    if (!size) return 0;
    buf[0] = 0;
    const uint64_t e = game_flag_entry(mgr, GAME_FLAG_TEXT, hash);
    uint64_t p = 0;
    if (e && !flag_get(e, game_flag_layout[GAME_FLAG_TEXT].value, &p, 8)) p = 0;
    const size_t n = size < 64 ? size : 64;
    if (!p || !flag_get(p, 0, buf, n)) return buf[0] = 0, 0;
    buf[n - 1] = 0;
    return 1;
}

int game_flag_set_bool(uint64_t mgr, uint32_t hash, int value) {
    const uint64_t e = game_flag_entry(mgr, GAME_FLAG_BOOL, hash);
    const uint8_t b = value ? 1 : 0;
    return e && flag_put(e, game_flag_layout[GAME_FLAG_BOOL].value, &b, 1);
}

int game_flag_set_int(uint64_t mgr, uint32_t hash, int32_t value) {
    const uint64_t e = game_flag_entry(mgr, GAME_FLAG_INT, hash);
    return e && flag_put(e, game_flag_layout[GAME_FLAG_INT].value, &value, 4);
}

int game_flag_bool64(uint64_t mgr, uint64_t id, int *at) {
    uint8_t head[16];
    uint32_t count = 0;
    uint64_t entries = 0, k;
    if (!mgr || !flag_get(mgr, FLAG_BOOL64, head, sizeof head)) return -1;
    memcpy(&count, head, 4), memcpy(&entries, head + 8, 8);
    if (!count || count > (1u << 20) || entries < 0x100000 || !game_guest_at(entries, 0, (uint64_t)count * 16)) return -1;
    uint8_t e[256 * 16];   /* (the list a part at a time: its entries 16 bytes, the id at +0 and the value at +12) */
    if (*at >= 0 && (uint32_t)*at < count && flag_get(entries, (uint64_t)*at * 16, e, 16) && (memcpy(&k, e, 8), k == id))
        return e[12] != 0;
    for (uint32_t i = 0; i < count; i += 256) {
        const uint32_t m = count - i < 256 ? count - i : 256;
        if (!flag_get(entries, (uint64_t)i * 16, e, (size_t)m * 16)) return -1;
        for (uint32_t j = 0; j < m; j++) {
            memcpy(&k, e + (size_t)j * 16, 8);
            if (k == id) {
                *at = (int)(i + j);
                return e[(size_t)j * 16 + 12] != 0;
            }
        }
    }
    return -1;
}

/* (the changes scan's: plain copies, as game_peek. It reads 4096 slots a present at three copies each, some 12,000 a frame,
   which a system call each would make several milliseconds) */
int game_flag_table(uint64_t mgr, int kind, GameFlagTable *h) {
    if (!mgr || kind < 0 || kind >= GAME_FLAG_KINDS) return 0;
    if (!flag_header(mgr, kind, 0, &h->entries, &h->table, &h->count, &h->size)) return 0;
    return h->entries >= 0x100000 && h->table >= 0x100000 && h->size && h->size <= FLAG_TABLE_MAX &&
        h->count <= h->size && hos_guest_range(h->table, (uint64_t)h->size * 8) &&
        (!h->count || hos_guest_range(h->entries, (uint64_t)h->count * game_flag_layout[kind].stride));
}

int game_flag_slot(const GameFlagTable *h, int kind, uint32_t slot, uint32_t *key, uint32_t *value) {
    uint32_t pair[2], again[2], v = 0;
    uint8_t b;
    *key = *value = 0;
    if (kind < 0 || kind >= GAME_FLAG_KINDS || slot >= h->size || !game_peek_at(h->table, slot * 8ULL, pair, sizeof pair))
        return -1;
    if (!pair[0]) return 0;
    if (pair[1] >= h->count) return -1;
    const uint64_t at = (uint64_t)pair[1] * game_flag_layout[kind].stride + game_flag_layout[kind].value;
    if (kind == GAME_FLAG_BOOL) {
        if (!game_peek_at(h->entries, at, &b, 1)) return -1;
        v = b;
    } else if (!game_peek_at(h->entries, at, &v, 4)) return -1;
    /* (the pair again: a slot rewritten while it was read names another entry's value) */
    if (!game_peek_at(h->table, slot * 8ULL, again, sizeof again) || memcmp(pair, again, sizeof pair)) return -1;
    *key = pair[0], *value = v;
    return 1;
}
