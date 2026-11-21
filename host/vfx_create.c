/* (longshot) HOS_NATIVE_VFX: f_812eed00, the effect resources' u16 placement arrays, on host code (wired in host/oot_vfx.c).

   The routine (main+0x12eed00; nn::vfx3's PlacementArray<unsigned short>::Initialize by its strings, called three times
   an entry by EmitterSetResource::Initialize f_81271340 when an effect's resource is set up: at an area's load and when
   effects are first made) takes x0 = the array {u16 *data, u32 count, u32 capacity, u8 owned, u8 flag}, x1 = an object
   whose +8 is an allocator (table at [x1+8]: 0x18 allocate(size, align), 0x48 a word for the heap record, 0x50 the heap
   record, 0x60 a flag) and whose own table's 0x10 frees, x2 = a list {void **items, s32 count, s32 stride} (each item's
   first word its key), x3 = a tag for the record. It allocates the u16 array (2 bytes an item), records it, allocates
   a scratch array (0x30 bytes an item) and zeroes it, keeps each nonzero key's first item (an entry {key, 0, 0, 0, 0,
   item}) by searching the entries kept so far, sorts the entries by key, largest first (libc++ std::sort, the comparator
   key > key, unsigned), and for each sorted entry stores the index of the first item with that key; then frees the scratch array.
   Both searches are linear for each item: the time grows with the square of the count.

   Here: the allocator's calls run as lifted code (a64_icall), with the game's x0..x7, its stack arguments and frame,
   x29 / x30 / SP as the game's; the rest is done on the host, in the game's order. With the list a plain array of
   pointers (stride 8), the two searches are a hash table's: the same entries in the same order (first occurrences),
   and since the kept keys are unique the sorted order is the only one there is, so any sort gives the game's bytes.
   With another stride the game's own loops are done as they are. The scratch array and the u16 array are fresh
   allocations; if either reaches the list, an item's key or the list's header, the game's loops are done as they are
   too (they read memory again as they go). The registers the routine leaves are its epilogue's, loaded from its
   frame (x19-x30, SP) and x0 = 1 (0 when an allocation failed); the scratch registers and the flags are the caller's to
   lose (f_81271340 reads w0 only). The dead stack below SP is not the game's. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(VFX_CREATE_TEST)   /* (tests/test_vfx_create.py: its own Ctx, memory and calls) */
#include "vfx_create_test.h"
#elif !defined(VFX_CREATE_STANDALONE)
#include "hos.h"
#define VFX_RANGE_FN hos_guest_range
#define VFX_MARK HOS_WRITTEN
#else
#include "a64.h"
void *vfx_guest_range(uint64_t a, uint64_t n);
#define VFX_RANGE_FN vfx_guest_range
#define VFX_MARK(p, n) ((void)0)
#endif

static inline uint64_t ld64(Ctx *c, uint64_t a) { return recomp_load64(c, a); }
static inline uint32_t ld32(Ctx *c, uint64_t a) { return (uint32_t)recomp_load32(c, a); }
static inline void st64(uint64_t a, uint64_t v) { memcpy(A64_PTR(a), &v, 8); VFX_MARK(A64_PTR(a), 8); }
static inline void st32(uint64_t a, uint32_t v) { memcpy(A64_PTR(a), &v, 4); VFX_MARK(A64_PTR(a), 4); }
static inline void st16(uint64_t a, uint16_t v) { memcpy(A64_PTR(a), &v, 2); VFX_MARK(A64_PTR(a), 2); }
static inline void st8(uint64_t a, uint8_t v) { *(uint8_t *)A64_PTR(a) = v; VFX_MARK(A64_PTR(a), 1); }

static inline int vc_ov(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return an && bn && a < b + bn && b < a + an; }

/* The kept entries: key, item and the index of the key's first item (the dedupe keeps that first item, and the game's
   second search finds that same index: the first item with the key), in first-occurrence order, then sorted. */
typedef struct { uint64_t key, item; uint32_t first; } VcEnt;
#define VC_LINEAR 24   /* (up to this many items the kept keys are searched in a line: cheaper than a table) */

/* 1 when key k (nonzero) was in the set, else adds it */
static inline int vc_seen(uint64_t *vc_set, uint64_t k, uint32_t mask) {
    uint32_t i = (uint32_t)((k * 0x9e3779b97f4a7c15ull) >> 32) & mask;
    while (vc_set[i]) {
        if (vc_set[i] == k) return 1;
        i = (i + 1) & mask;
    }
    vc_set[i] = k;
    return 0;
}
static void vc_sort(VcEnt *e, VcEnt *vc_tmp, uint32_t u) {   /* largest key first (the game's comparator: key > key); keys unique */
    if (u <= 32) {
        for (uint32_t i = 1; i < u; i++) {
            const VcEnt cur = e[i];
            uint32_t j = i;
            for (; j > 0 && e[j - 1].key < cur.key; j--) e[j] = e[j - 1];
            e[j] = cur;
        }
        return;
    }
    VcEnt *src = e, *dst = vc_tmp;
    for (uint32_t w = 1; w < u; w *= 2) {   /* (bottom-up merge sort) */
        for (uint32_t lo = 0; lo < u; lo += 2 * w) {
            uint32_t a = lo, mid = lo + w < u ? lo + w : u, b = mid, hi = lo + 2 * w < u ? lo + 2 * w : u, k = lo;
            while (a < mid && b < hi) dst[k++] = src[a].key > src[b].key ? src[a++] : src[b++];
            while (a < mid) dst[k++] = src[a++];
            while (b < hi) dst[k++] = src[b++];
        }
        VcEnt *t = src;
        src = dst, dst = t;
    }
    if (src != e) memcpy(e, src, (size_t)u * sizeof *e);
}
/* the list's kept entries, sorted, into vc_ent: their count, or -1 when an item cannot be read or one of the two
   ranges given (the arrays the game writes as it goes) reaches an item's key */
static int vc_collect(const uint8_t *pl, uint32_t n, uint64_t w1, uint64_t w1n, uint64_t w2, uint64_t w2n, VcEnt **result) {
    uint32_t mask = 0, cap = 0;
    *result = NULL;
    /* Bound scratch even when almost all input keys are duplicates. */
    if (n > 65536) return -1;
    if (n > VC_LINEAR) {
        cap = 64;
        while ((uint64_t)cap < (uint64_t)n * 2) {
            if (cap > UINT32_MAX / 2) return -1;
            cap <<= 1;
        }
        mask = cap - 1;
    }
    VcEnt *vc_ent = (VcEnt *)malloc((size_t)n * sizeof *vc_ent);
    VcEnt *vc_tmp = (VcEnt *)malloc((size_t)n * sizeof *vc_tmp);
    uint64_t *vc_set = cap ? (uint64_t *)calloc(cap, sizeof *vc_set) : NULL;
    if (!vc_ent || !vc_tmp || (cap && !vc_set)) {
        free(vc_ent), free(vc_tmp), free(vc_set);
        return -1;
    }
    uint32_t u = 0;
    for (uint32_t j = 0; j < n; j++) {
        uint64_t item, key;
        memcpy(&item, pl + (size_t)j * 8, 8);
        const uint8_t *ip = (const uint8_t *)VFX_RANGE_FN(item, 8);
        if (!ip || vc_ov(w1, w1n, item, 8) || vc_ov(w2, w2n, item, 8)) {
            free(vc_ent), free(vc_tmp), free(vc_set);
            return -1;
        }
        memcpy(&key, ip, 8);
        if (!key) continue;
        if (mask) {
            if (vc_seen(vc_set, key, mask)) continue;
        } else {
            uint32_t i = 0;
            while (i < u && vc_ent[i].key != key) i++;
            if (i < u) continue;
        }
        vc_ent[u].key = key, vc_ent[u].item = item, vc_ent[u].first = j;
        u++;
    }
    vc_sort(vc_ent, vc_tmp, u);
    free(vc_tmp), free(vc_set);
    *result = vc_ent;
    return (int)u;
}

/* the game's own loops, as they are (0x812eee34..0x812ef0d4), reading memory as they go */
static void vc_literal(Ctx *c, uint64_t x2, uint64_t x20, uint64_t T, uint32_t n) {
    const int64_t cnt = (int64_t)(int32_t)ld32(c, x2 + 8), stride = (int64_t)(int32_t)ld32(c, x2 + 0xc);
    if (cnt * stride == 0) return;
    uint64_t p = ld64(c, x2);
    const uint64_t end = p + (uint64_t)(cnt * stride);
    uint32_t u = 0;
    do {
        const uint64_t item = ld64(c, p), key = ld64(c, item);
        if (key) {
            uint64_t e = T;
            const uint64_t stop = T + (uint64_t)u * 0x30;
            while (e != stop && ld64(c, e) != key) e += 0x30;
            if (e == stop) {
                u++;
                st64(stop, key), st64(stop + 8, 0), st32(stop + 0x10, 0), st64(stop + 0x18, 0), st64(stop + 0x20, 0);
                st64(stop + 0x28, item);
            }
        }
        p += 8;
    } while (p != end);
    if (!u) return;
    const uint32_t m = n < u ? n : u;   /* (the sorted range: csel w27, w23, lo) */
    {   /* std::sort of the first m entries by key, largest first: unique keys, so the result is the only sorted order */
        uint8_t *t = (uint8_t *)A64_PTR(T);
        for (uint32_t i = 1; i < m; i++) {   /* (insertion sort: m is small on this path) */
            uint8_t cur[0x30];
            memcpy(cur, t + (size_t)i * 0x30, 0x30);
            uint64_t ck;
            memcpy(&ck, cur, 8);
            uint32_t j = i;
            for (; j > 0; j--) {
                uint64_t pk;
                memcpy(&pk, t + (size_t)(j - 1) * 0x30, 8);
                if (pk >= ck) break;   /* (largest first) */
                memcpy(t + (size_t)j * 0x30, t + (size_t)(j - 1) * 0x30, 0x30);
            }
            memcpy(t + (size_t)j * 0x30, cur, 0x30);
        }
        VFX_MARK(t, (size_t)m * 0x30);
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i < u; i++) {
        const uint64_t key = ld64(c, ld64(c, T + (uint64_t)i * 0x30 + 0x28));
        uint64_t q = ld64(c, x2);
        const int64_t st = (int64_t)(int32_t)ld32(c, x2 + 0xc);
        for (uint64_t j = 0; j < (uint64_t)(int64_t)(int32_t)n; j++, q += (uint64_t)st)
            if (ld64(c, ld64(c, q)) == key) {
                st16(ld64(c, x20) + (uint64_t)(int64_t)(int32_t)k * 2, (uint16_t)j);
                k++;
                break;
            }
    }
}

/* returns 1 when the list is a plain pointer array whose items' keys the fresh arrays cannot reach, and does it fast */
static int vc_fast(Ctx *c, uint64_t x2, uint64_t x20, uint64_t T, uint32_t n) {
    const int32_t cnt = (int32_t)ld32(c, x2 + 8), stride = (int32_t)ld32(c, x2 + 0xc);
    if (stride != 8 || cnt <= 0 || (uint32_t)cnt != n) return 0;
    const uint64_t base = ld64(c, x2), out = ld64(c, x20), tn = (uint64_t)n * 0x30, on = (uint64_t)n * 2;
    const uint8_t *pl = (const uint8_t *)VFX_RANGE_FN(base, (uint64_t)n * 8);
    if (!pl || vc_ov(T, tn, base, (uint64_t)n * 8) || vc_ov(out, on, base, (uint64_t)n * 8) || vc_ov(T, tn, x2, 16) ||
        vc_ov(out, on, x2, 16) || vc_ov(out, on, T, tn) || vc_ov(out, on, x20, 8))
        return 0;
    VcEnt *vc_ent;
    const int u = vc_collect(pl, n, T, tn, out, on, &vc_ent);   /* (nothing written yet: it may still say no) */
    if (u < 0) return 0;
    uint8_t *t = (uint8_t *)A64_PTR(T), *o = (uint8_t *)A64_PTR(out);
    for (int i = 0; i < u; i++) {   /* {key, 0, 0, 0, 0, item}, sorted (the rest zero from the memset); the first indices */
        uint8_t *e = t + (size_t)i * 0x30;
        const uint16_t j = (uint16_t)vc_ent[i].first;
        memset(e, 0, 0x28);
        memcpy(e, &vc_ent[i].key, 8), memcpy(e + 0x28, &vc_ent[i].item, 8);
        memcpy(o + (size_t)i * 2, &j, 2);
    }
    if (u) VFX_MARK(t, (size_t)u * 0x30), VFX_MARK(o, (size_t)u * 2);
    free(vc_ent);
    return 1;
}

/* the allocator's calls (lifted) */
static uint64_t vc_call(Ctx *c, uint64_t obj, uint32_t slot, uint64_t ret) {
    c->x[0] = obj, c->x[30] = ret, c->x[8] = ld64(c, ld64(c, obj) + slot);
    a64_icall(c, c->x[8]);
    return c->x[0];
}

int vfx_create_812eed00(Ctx *c) {
    const uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], sp0 = c->x[31], F = sp0 - 0x80;
    uint8_t *fr = (uint8_t *)VFX_RANGE_FN(F, 0x80);
    const uint8_t *hd = (const uint8_t *)VFX_RANGE_FN(x2, 16);
    if (!fr || !hd || vc_ov(F, 0x80, x2, 16) || vc_ov(F, 0x80, x0, 0x12) || vc_ov(F, 0x80, x1, 0x10)) return 0;
    /* the prologue: x29 x30 at +0x20, x27 +0x30, x26 x25 +0x40, x24 x23 +0x50, x22 x21 +0x60, x20 x19 +0x70 */
    st64(F + 0x20, c->x[29]), st64(F + 0x28, c->x[30]), st64(F + 0x30, c->x[27]);
    st64(F + 0x40, c->x[26]), st64(F + 0x48, c->x[25]), st64(F + 0x50, c->x[24]), st64(F + 0x58, c->x[23]);
    st64(F + 0x60, c->x[22]), st64(F + 0x68, c->x[21]), st64(F + 0x70, c->x[20]), st64(F + 0x78, c->x[19]);
    uint64_t result = 1;
    const uint32_t n = ld32(c, x2 + 8);
    if (n) {
        c->x[31] = F, c->x[29] = F + 0x20;
        const uint64_t A = x1 + 8, nn = (uint64_t)(int64_t)(int32_t)n;
        c->x[1] = nn << 1, c->x[2] = 2;
        const uint64_t p = vc_call(c, A, 0x18, 0x812eed60ull);
        if (!p) {
            result = 0;
            goto out;
        }
        const uint64_t w = vc_call(c, A, 0x48, 0x812eed78ull);
        st64(F, nn << 1), st64(F + 8, 2), st64(F + 0x10, w);
        c->x[1] = p, c->x[2] = 0x83d22624ull, c->x[3] = p, c->x[4] = x3, c->x[5] = 0x83d964a0ull, c->x[6] = 0x83d89f4eull,
        c->x[7] = 0x250, c->x[9] = 2;
        vc_call(c, A, 0x50, 0x812eedbcull);
        st64(x0, p), st32(x0 + 8, n), st32(x0 + 0xc, n);
        const uint64_t f = vc_call(c, A, 0x60, 0x812eedd4ull);
        st8(x0 + 0x11, (uint8_t)(f & 1)), st8(x0 + 0x10, 1);
        const uint64_t tn = nn * 0x30;
        c->x[1] = tn, c->x[2] = 8;
        const uint64_t T = vc_call(c, A, 0x18, 0x812eee04ull);
        if (!T) {
            result = 0;
            goto out;
        }
        uint8_t *tp = (uint8_t *)VFX_RANGE_FN(T, tn);
        if (tp) memset(tp, 0, (size_t)tn), VFX_MARK(tp, (size_t)tn);
        else for (uint64_t i = 0; i < tn; i += 8) st64(T + i, 0);   /* (as the game's memset would fault: by the lift's load / store) */
        if (!vc_fast(c, x2, x0, T, n)) vc_literal(c, x2, x0, T, n);
        c->x[1] = T;
        vc_call(c, x1, 0x10, 0x812ef0ecull);   /* (the free: x1's own table) */
    }
out:
    c->x[0] = result;
    c->x[20] = ld64(c, F + 0x70), c->x[19] = ld64(c, F + 0x78), c->x[22] = ld64(c, F + 0x60), c->x[21] = ld64(c, F + 0x68);
    c->x[27] = ld64(c, F + 0x30), c->x[24] = ld64(c, F + 0x50), c->x[23] = ld64(c, F + 0x58);
    c->x[26] = ld64(c, F + 0x40), c->x[25] = ld64(c, F + 0x48), c->x[29] = ld64(c, F + 0x20), c->x[30] = ld64(c, F + 0x28);
    c->x[31] = sp0;
    return 1;
}

/* (HOS_NATIVE_VFX=check, host/oot_vfx.c) the u16 array the routine leaves for the list at x2, computed on the host
   from the list as it is (a plain pointer array only): its entry count, or -1 when it cannot say */
int vfx_create_expect(uint64_t x2, uint16_t *out, uint32_t cap) {
    const uint8_t *hd = (const uint8_t *)VFX_RANGE_FN(x2, 16);
    if (!hd) return -1;
    uint64_t base;
    int32_t cnt, stride;
    memcpy(&base, hd, 8), memcpy(&cnt, hd + 8, 4), memcpy(&stride, hd + 12, 4);
    if (stride != 8 || cnt <= 0 || (uint32_t)cnt > cap) return -1;
    const uint8_t *pl = (const uint8_t *)VFX_RANGE_FN(base, (uint64_t)cnt * 8);
    VcEnt *vc_ent = NULL;
    const int u = pl ? vc_collect(pl, (uint32_t)cnt, 0, 0, 0, 0, &vc_ent) : -1;
    for (int i = 0; i < u; i++) out[i] = (uint16_t)vc_ent[i].first;
    free(vc_ent);
    return u;
}

/* ==== f_812ef8c0: the effect resources' entry arrays ================================================================
   The same pattern without the u16 array (main+0x12ef8c0, also under EmitterSetResource::Initialize): x0 = an object that
   keeps the entries ({key, 0, 0, 0, 0, item}, 0x30 bytes, at [x0+0x58], their count at [x0+0x70], read and written as
   each is kept), x1 = the allocator itself (0x18 allocate, 0x48, 0x50 the heap record), x2 = the list, x3 = a tag. It
   allocates and records the entry array, hands it to the container at x0+0x78 (f_8087f940 clears it first when it holds
   one: two zero words; f_808807b0 stores {array, size}), stores [x0+0x58..0x6a) and zeroes the array, keeps each
   nonzero key's first item by searching the kept ones (from the count already at +0x70), sorts the first
   min([x0+0x60], count) by key, largest first (std::sort, f_812f2f40), and sets the flag bytes +0x74 / +0x88.
   Here: the allocator's calls lifted as for f_812eed00; with the count at 0 to begin with (a new object's), a pointer
   array and the arrays out of the list's way, the keys found are unique and the host does the rest; otherwise the
   game's loop runs as it is and the game's own std::sort is called (lifted), since equal keys could then meet. */
int vfx_create_812ef8c0(Ctx *c) {
    const uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], sp0 = c->x[31], F = sp0 - 0x70;
    uint8_t *fr = (uint8_t *)VFX_RANGE_FN(F, 0x70), *ob = (uint8_t *)VFX_RANGE_FN(x0, 0x90);
    const uint8_t *hd = (const uint8_t *)VFX_RANGE_FN(x2, 16);
    if (!fr || !ob || !hd || vc_ov(F, 0x70, x2, 16) || vc_ov(F, 0x70, x0, 0x90) || vc_ov(F, 0x70, x1, 8) ||
        vc_ov(x0 + 0x58, 0x38, x2, 16) || (int32_t)ld32(c, x2 + 8) < 0)
        return 0;
    /* the prologue: x29 x30 at +0x20, x25 +0x30, x24 x23 +0x40, x22 x21 +0x50, x20 x19 +0x60 */
    st64(F + 0x20, c->x[29]), st64(F + 0x28, c->x[30]), st64(F + 0x30, c->x[25]);
    st64(F + 0x40, c->x[24]), st64(F + 0x48, c->x[23]), st64(F + 0x50, c->x[22]), st64(F + 0x58, c->x[21]);
    st64(F + 0x60, c->x[20]), st64(F + 0x68, c->x[19]);
    uint64_t result = 1;
    const uint32_t n = ld32(c, x2 + 8);
    if (n) {
        c->x[31] = F, c->x[29] = F + 0x20;
        const uint64_t tn = (uint64_t)(int64_t)(int32_t)n * 0x30;
        c->x[1] = tn, c->x[2] = 8;
        const uint64_t T = vc_call(c, x1, 0x18, 0x812ef91cull);
        if (!T) {
            result = 0;
            goto out;
        }
        const uint64_t w = vc_call(c, x1, 0x48, 0x812ef934ull);
        st64(F, tn), st64(F + 8, 8), st64(F + 0x10, w);
        c->x[1] = T, c->x[2] = 0x83d22624ull, c->x[3] = T, c->x[4] = x3, c->x[5] = 0x83d631cbull, c->x[6] = 0x83dd7010ull,
        c->x[7] = 0x371, c->x[9] = 8;
        vc_call(c, x1, 0x50, 0x812ef978ull);
        if (ld64(c, x0 + 0x80)) st64(x0 + 0x78, 0), st64(x0 + 0x80, 0);   /* f_8087f940 */
        st64(x0 + 0x78, T), st64(x0 + 0x80, tn);                           /* f_808807b0 */
        st64(x0 + 0x58, T), st32(x0 + 0x60, n), st32(x0 + 0x64, (uint32_t)(tn / 0x30));
        uint8_t *tp = (uint8_t *)VFX_RANGE_FN(T, tn);
        if (tp) memset(tp, 0, (size_t)tn), VFX_MARK(tp, (size_t)tn);
        else c->x[0] = T, c->x[1] = 0, c->x[2] = tn, c->x[30] = 0x812ef9d4ull, a64_icall(c, 0x8572f300ull);   /* (memset; 0x83c62360 is its veneer) */
        st16(x0 + 0x68, 1), st8(x0 + 0x74, 1);
        /* the dedupe */
        int fast = 0;
        const int32_t cnt = (int32_t)ld32(c, x2 + 8), stride = (int32_t)ld32(c, x2 + 0xc);
        if (stride == 8 && cnt > 0 && (uint32_t)cnt == n && ld32(c, x0 + 0x70) == 0) {
            const uint64_t base = ld64(c, x2), ln = (uint64_t)n * 8;
            const uint8_t *pl = (const uint8_t *)VFX_RANGE_FN(base, ln);
            if (pl && !vc_ov(T, tn, base, ln) && !vc_ov(T, tn, x2, 16) && !vc_ov(T, tn, x0 + 0x58, 0x1e) &&
                !vc_ov(x0 + 0x58, 0x1e, base, ln)) {
                VcEnt *vc_ent;
                const int u = vc_collect(pl, n, T, tn, x0 + 0x58, 0x1e, &vc_ent);
                if (u >= 0) {
                    fast = 1;
                    uint8_t *t = (uint8_t *)A64_PTR(T);
                    for (int i = 0; i < u; i++) {   /* (sorted already: the sort below sees them in order) */
                        uint8_t *e = t + (size_t)i * 0x30;
                        memcpy(e, &vc_ent[i].key, 8), memcpy(e + 0x28, &vc_ent[i].item, 8);
                    }
                    if (u) VFX_MARK(t, (size_t)u * 0x30);
                    st32(x0 + 0x70, (uint32_t)u);
                }
                free(vc_ent);
            }
        }
        if (!fast) {   /* the game's loop as it is (0x812ef9e0..0x812efafc), then its own sort */
            const int64_t lc = cnt, ls = stride;
            if (lc * ls) {
                uint64_t p = ld64(c, x2);
                const uint64_t end = p + (uint64_t)(lc * ls);
                do {
                    const uint64_t item = ld64(c, p), key = ld64(c, item);
                    if (key) {
                        const uint32_t u = ld32(c, x0 + 0x70);
                        uint64_t e = ld64(c, x0 + 0x58);
                        const uint64_t stop = e + (uint64_t)(int64_t)(int32_t)u * 0x30;
                        while (e != stop && ld64(c, e) != key) e += 0x30;
                        if (e == stop) {
                            st32(x0 + 0x70, u + 1);
                            st64(stop, key), st64(stop + 8, 0), st32(stop + 0x10, 0), st64(stop + 0x18, 0), st64(stop + 0x20, 0);
                            st64(stop + 0x28, item);
                        }
                    }
                    p += 8;
                } while (p != end);
            }
            const uint32_t u = ld32(c, x0 + 0x70), cap = ld32(c, x0 + 0x60), m = cap < u ? cap : u;
            if (m) {
                const uint64_t b = ld64(c, x0 + 0x58), mm = (uint64_t)(int64_t)(int32_t)m;
                const int lz = __builtin_clzll(mm);
                c->x[0] = b, c->x[1] = b + mm * 0x30, c->x[2] = F + 0x3f, c->x[3] = (uint64_t)(lz * 2) ^ 0x7e, c->x[4] = 1;
                c->x[30] = 0x812efb3cull;
                a64_icall(c, 0x812f2f40ull);
            }
        }
        st8(x0 + 0x74, 0);
    }
out:
    if (result) st8(x0 + 0x88, 1);
    c->x[0] = result;
    c->x[20] = ld64(c, F + 0x60), c->x[19] = ld64(c, F + 0x68), c->x[22] = ld64(c, F + 0x50), c->x[21] = ld64(c, F + 0x58);
    c->x[25] = ld64(c, F + 0x30), c->x[24] = ld64(c, F + 0x40), c->x[23] = ld64(c, F + 0x48);
    c->x[29] = ld64(c, F + 0x20), c->x[30] = ld64(c, F + 0x28);
    c->x[31] = sp0;
    return 1;
}

/* (HOS_NATIVE_VFX=check, host/oot_vfx.c) f_812ef8c0's entry array for the list at x2 when the object's kept count was
   0, computed on the host from the list as it is (a plain pointer array only): u entries of 0x30 bytes into out, u, or
   -1 when it cannot say */
int vfx_create_ef8c0_expect(uint64_t x2, uint8_t *out, uint32_t cap) {
    const uint8_t *hd = (const uint8_t *)VFX_RANGE_FN(x2, 16);
    if (!hd) return -1;
    uint64_t base;
    int32_t cnt, stride;
    memcpy(&base, hd, 8), memcpy(&cnt, hd + 8, 4), memcpy(&stride, hd + 12, 4);
    if (stride != 8 || cnt <= 0 || (uint32_t)cnt > cap) return -1;
    const uint8_t *pl = (const uint8_t *)VFX_RANGE_FN(base, (uint64_t)cnt * 8);
    VcEnt *vc_ent = NULL;
    const int u = pl ? vc_collect(pl, (uint32_t)cnt, 0, 0, 0, 0, &vc_ent) : -1;
    if (u < 0 || (uint32_t)u > cap) { free(vc_ent); return -1; }
    memset(out, 0, (size_t)u * 0x30);
    for (int i = 0; i < u; i++) memcpy(out + (size_t)i * 0x30, &vc_ent[i].key, 8), memcpy(out + (size_t)i * 0x30 + 0x28, &vc_ent[i].item, 8);
    free(vc_ent);
    return u;
}
