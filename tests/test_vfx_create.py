"""host/vfx_create.c (HOS_NATIVE_VFX: the effect resources' u16 placement arrays and entry arrays, the game's f_812eed00
and f_812ef8c0) against models of the game's own loops, written here from their instructions, with nothing from the
game.

The model (per call: x0 an array header, x1 an allocator holder whose +8 is the allocator, x2 a list {items, count,
stride}, x3 a tag): allocate 2 * count bytes (align 2), the heap record's two calls, the header's words, the flag call,
allocate 0x30 * count (align 8) and zero it; walk the list 8 bytes at a time over count * stride bytes: an item's
first word is its key, a nonzero key not yet kept is kept as {key, 0, 0, 0, 0, item} by searching the kept ones in
order; sort the first min(count, kept) entries by key, largest first; for each kept entry, the index of the first of
the count items (at the stride) whose key is its key, stored as a u16; free the scratch array. Return 1, or 0 when an
allocation failed.

Checked, for random lists (counts 0 to 600, few distinct keys or all distinct, zeros, the same item twice, stride 8 or
16; allocations that fail first or second), with the same allocator for both (a bump allocator over a flat memory, its
calls logged): every byte of memory the same (the arrays, the heap around them, the frame the routine leaves below its
caller's stack pointer but the return address), the log of allocator calls the same (target, x0..x7, the three stack
words of the heap record's call, x29, x30, SP), the registers the routine leaves (x0, x19-x30, SP) its epilogue's.

The second model (f_812ef8c0; x0 an object, x1 the allocator itself, x2 a list, x3 a tag): allocate 0x30 * count (align
8), the heap record's two calls, the container at x0+0x78 cleared when it holds one and then given {array, size}, the
object's words at +0x58 / +0x60 / +0x64, the array zeroed, the flags +0x68 / +0x74; walk the list as above, keeping
entries after the kept count already at x0+0x70 (re-read and stored at each one kept); sort the first min(count, kept)
by key, largest first (the game's std::sort: a call, here a stand-in that sorts); the flag +0x74 cleared, +0x88 set
(not when the allocation failed). Checked the same way, with kept counts of 0 (a new object's) and 1 to 3 (the game's
loop and sort then run as they are on the host side too).

python -I -B tests/test_vfx_create.py [--cc clang]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HEADER = r'''
/* the test's stand-ins for the lift's runtime: a flat memory at 0x20000000 */
#include <stdint.h>
#include <string.h>
typedef struct Ctx { uint64_t x[32]; } Ctx;
#define MEM_BASE 0x20000000ull
#define MEM_N 0x800000ull
extern uint8_t mem[MEM_N];
#define A64_PTR(a) (mem + ((uint64_t)(a) - MEM_BASE))
static inline uint64_t recomp_load64(Ctx *c, uint64_t a) { uint64_t v; (void)c; memcpy(&v, A64_PTR(a), 8); return v; }
static inline uint64_t recomp_load32(Ctx *c, uint64_t a) { uint32_t v; (void)c; memcpy(&v, A64_PTR(a), 4); return v; }
void a64_icall(Ctx *c, uint64_t target);
void *test_range(uint64_t a, uint64_t n);
#define VFX_RANGE_FN test_range
#define VFX_MARK(p, n) ((void)0)
'''

FIXTURE = r'''
#include <stdio.h>
#include <stdlib.h>
#include "vfx_create_test.h"

int vfx_create_812eed00(Ctx *c);
int vfx_create_812ef8c0(Ctx *c);
uint8_t mem[MEM_N];
void *test_range(uint64_t a, uint64_t n) { return a >= MEM_BASE && n <= MEM_N && a - MEM_BASE <= MEM_N - n ? A64_PTR(a) : NULL; }
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (case %d)\n", __LINE__, #x, cs); exit(1); } } while (0)
static int cs;
static uint64_t rs = 0x2545f4914f6cdd1dull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static uint64_t g64(uint64_t a) { uint64_t v; memcpy(&v, A64_PTR(a), 8); return v; }
static uint32_t g32(uint64_t a) { uint32_t v; memcpy(&v, A64_PTR(a), 4); return v; }
static void p64(uint64_t a, uint64_t v) { memcpy(A64_PTR(a), &v, 8); }
static void p32(uint64_t a, uint32_t v) { memcpy(A64_PTR(a), &v, 4); }

/* the allocator: slots 0x18 allocate (bump, 64-byte steps, a limit), 0x48 returns 7, 0x50 and the free return, 0x60 a flag;
   every call logged */
enum { F_ALLOC = 0x30000000, F_RET = 0x30000010, F_SEVEN = 0x30000020, F_FLAG = 0x30000030 };
#define F_SORT 0x812f2f40ull   /* (f_812ef8c0's std::sort: entries [x0, x1) of 0x30 bytes, largest key first) */
typedef struct { uint64_t t, x[8], s[3], x29, x30, sp; } Call;
static Call log_[64];
static int nlog;
void a64_icall(Ctx *c, uint64_t target) {
    Call *l = &log_[target == F_SORT ? 63 : nlog++];   /* (the sort is not logged: the host's own fast path sorts itself) */
    l->t = target;
    memcpy(l->x, c->x, 64);
    l->x29 = c->x[29], l->x30 = c->x[30], l->sp = c->x[31];
    for (int k = 0; k < 3; k++) l->s[k] = target == F_RET && c->x[2] == 0x83d22624ull ? g64(c->x[31] + 8 * k) : 0;
    switch (target) {
    case F_ALLOC: {
        const uint64_t cur = g64(c->x[0] + 0x100), nxt = (cur + c->x[1] + 0x3f) & ~0x3full;
        if (nxt > g64(c->x[0] + 0x110)) { c->x[0] = 0; return; }
        p64(c->x[0] + 0x100, nxt);
        c->x[0] = cur;
        return;
    }
    case F_SEVEN: c->x[0] = 7; return;
    case F_FLAG: c->x[0] = mem[c->x[0] + 0x108 - MEM_BASE]; return;
    case F_SORT: {
        const uint64_t b = c->x[0], m = (c->x[1] - b) / 0x30;
        for (uint64_t i = 1; i < m; i++)
            for (uint64_t j = i; j > 0 && g64(b + 0x30 * (j - 1)) < g64(b + 0x30 * j); j--) {
                uint8_t t[0x30];
                memcpy(t, A64_PTR(b + 0x30 * j), 0x30), memcpy(A64_PTR(b + 0x30 * j), A64_PTR(b + 0x30 * (j - 1)), 0x30);
                memcpy(A64_PTR(b + 0x30 * (j - 1)), t, 0x30);
            }
        return;
    }
    default: return;
    }
}

/* the model of the game's routine, in its order */
static uint64_t model(Ctx *c) {
    const uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], sp0 = c->x[31], F = sp0 - 0x80;
    const uint64_t x19 = c->x[19], x20 = c->x[20], x21 = c->x[21], x22 = c->x[22], x23 = c->x[23], x24 = c->x[24];
    const uint64_t x25 = c->x[25], x26 = c->x[26], x27 = c->x[27], x29 = c->x[29], x30 = c->x[30];
    p64(F + 0x20, x29), p64(F + 0x28, x30), p64(F + 0x30, x27), p64(F + 0x40, x26), p64(F + 0x48, x25);
    p64(F + 0x50, x24), p64(F + 0x58, x23), p64(F + 0x60, x22), p64(F + 0x68, x21), p64(F + 0x70, x20), p64(F + 0x78, x19);
    uint64_t r = 1;
    const uint32_t n = g32(x2 + 8);
    if (n) {
        const uint64_t A = x1 + 8, nn = (uint64_t)(int64_t)(int32_t)n;
        c->x[31] = F, c->x[29] = F + 0x20;
        c->x[0] = A, c->x[1] = nn * 2, c->x[2] = 2, c->x[30] = 0x812eed60ull;
        a64_icall(c, g64(g64(A) + 0x18));
        const uint64_t p = c->x[0];
        if (!p) { r = 0; goto out; }
        c->x[0] = A, c->x[30] = 0x812eed78ull;
        a64_icall(c, g64(g64(A) + 0x48));
        const uint64_t w = c->x[0];
        p64(F, nn * 2), p64(F + 8, 2), p64(F + 0x10, w);
        c->x[0] = A, c->x[1] = p, c->x[2] = 0x83d22624ull, c->x[3] = p, c->x[4] = x3, c->x[5] = 0x83d964a0ull,
        c->x[6] = 0x83d89f4eull, c->x[7] = 0x250, c->x[30] = 0x812eedbcull;
        a64_icall(c, g64(g64(A) + 0x50));
        p64(x0, p), p32(x0 + 8, n), p32(x0 + 0xc, n);
        c->x[0] = A, c->x[30] = 0x812eedd4ull;
        a64_icall(c, g64(g64(A) + 0x60));
        mem[x0 + 0x11 - MEM_BASE] = (uint8_t)(c->x[0] & 1), mem[x0 + 0x10 - MEM_BASE] = 1;
        c->x[0] = A, c->x[1] = nn * 0x30, c->x[2] = 8, c->x[30] = 0x812eee04ull;
        a64_icall(c, g64(g64(A) + 0x18));
        const uint64_t T = c->x[0];
        if (!T) { r = 0; goto out; }
        memset(A64_PTR(T), 0, (size_t)(nn * 0x30));
        const int64_t cnt = (int32_t)g32(x2 + 8), st = (int32_t)g32(x2 + 0xc);
        uint32_t u = 0;
        if (cnt * st) {
            uint64_t q = g64(x2);
            const uint64_t end = q + (uint64_t)(cnt * st);
            do {
                const uint64_t item = g64(q), key = g64(item);
                if (key) {
                    uint32_t i = 0;
                    while (i < u && g64(T + 0x30ull * i) != key) i++;
                    if (i == u) p64(T + 0x30ull * u, key), p64(T + 0x30ull * u + 0x28, item), u++;
                }
                q += 8;
            } while (q != end);
            const uint32_t m = n < u ? n : u;
            for (uint32_t i = 1; i < m; i++)   /* (sort, largest first: a selection by insertion) */
                for (uint32_t j = i; j > 0 && g64(T + 0x30ull * (j - 1)) < g64(T + 0x30ull * j); j--) {
                    uint8_t t[0x30];
                    memcpy(t, A64_PTR(T + 0x30ull * j), 0x30), memcpy(A64_PTR(T + 0x30ull * j), A64_PTR(T + 0x30ull * (j - 1)), 0x30);
                    memcpy(A64_PTR(T + 0x30ull * (j - 1)), t, 0x30);
                }
            uint32_t k = 0;
            for (uint32_t i = 0; i < u; i++) {
                const uint64_t key = g64(g64(T + 0x30ull * i + 0x28));
                for (uint64_t j = 0; j < nn; j++)
                    if (g64(g64(g64(x2) + j * (uint64_t)st)) == key) {
                        memcpy(A64_PTR(g64(x0) + 2ull * k), &(uint16_t){(uint16_t)j}, 2);
                        k++;
                        break;
                    }
            }
        }
        c->x[0] = x1, c->x[1] = T, c->x[30] = 0x812ef0ecull;
        a64_icall(c, g64(g64(x1) + 0x10));
    }
out:
    c->x[0] = r;
    c->x[19] = x19, c->x[20] = x20, c->x[21] = x21, c->x[22] = x22, c->x[23] = x23, c->x[24] = x24, c->x[25] = x25;
    c->x[26] = x26, c->x[27] = x27, c->x[29] = x29, c->x[30] = x30, c->x[31] = sp0;
    return r;
}

/* the model of f_812ef8c0, in its order */
static void p16(uint64_t a, uint16_t v) { memcpy(A64_PTR(a), &v, 2); }
static uint64_t model2(Ctx *c) {
    const uint64_t o = c->x[0], al = c->x[1], x2 = c->x[2], x3 = c->x[3], sp0 = c->x[31], F = sp0 - 0x70;
    const uint64_t x19 = c->x[19], x20 = c->x[20], x21 = c->x[21], x22 = c->x[22], x23 = c->x[23], x24 = c->x[24];
    const uint64_t x25 = c->x[25], x29 = c->x[29], x30 = c->x[30];
    p64(F + 0x20, x29), p64(F + 0x28, x30), p64(F + 0x30, x25), p64(F + 0x40, x24), p64(F + 0x48, x23);
    p64(F + 0x50, x22), p64(F + 0x58, x21), p64(F + 0x60, x20), p64(F + 0x68, x19);
    uint64_t r = 1;
    const uint32_t n = g32(x2 + 8);
    if (n) {
        const uint64_t tn = (uint64_t)(int64_t)(int32_t)n * 0x30;
        c->x[31] = F, c->x[29] = F + 0x20;
        c->x[0] = al, c->x[1] = tn, c->x[2] = 8, c->x[30] = 0x812ef91cull;
        a64_icall(c, g64(g64(al) + 0x18));
        const uint64_t T = c->x[0];
        if (!T) { r = 0; goto out; }
        c->x[0] = al, c->x[30] = 0x812ef934ull;
        a64_icall(c, g64(g64(al) + 0x48));
        p64(F, tn), p64(F + 8, 8), p64(F + 0x10, c->x[0]);
        c->x[0] = al, c->x[1] = T, c->x[2] = 0x83d22624ull, c->x[3] = T, c->x[4] = x3, c->x[5] = 0x83d631cbull,
        c->x[6] = 0x83dd7010ull, c->x[7] = 0x371, c->x[30] = 0x812ef978ull;
        a64_icall(c, g64(g64(al) + 0x50));
        if (g64(o + 0x80)) p64(o + 0x78, 0), p64(o + 0x80, 0);
        p64(o + 0x78, T), p64(o + 0x80, tn);
        p64(o + 0x58, T), p32(o + 0x60, n), p32(o + 0x64, (uint32_t)(tn / 0x30));
        memset(A64_PTR(T), 0, (size_t)tn);
        p16(o + 0x68, 1), mem[o + 0x74 - MEM_BASE] = 1;
        const int64_t cnt = (int32_t)g32(x2 + 8), st = (int32_t)g32(x2 + 0xc);
        if (cnt * st) {
            uint64_t q = g64(x2);
            const uint64_t end = q + (uint64_t)(cnt * st);
            do {
                const uint64_t item = g64(q), key = g64(item);
                if (key) {
                    const uint32_t u = g32(o + 0x70);
                    const uint64_t b = g64(o + 0x58);
                    uint32_t i = 0;
                    while (i < u && g64(b + 0x30ull * i) != key) i++;
                    if (i == u) {
                        const uint64_t e = b + 0x30ull * u;
                        p32(o + 0x70, u + 1);
                        p64(e, key), p64(e + 8, 0), p32(e + 0x10, 0), p64(e + 0x18, 0), p64(e + 0x20, 0), p64(e + 0x28, item);
                    }
                }
                q += 8;
            } while (q != end);
        }
        const uint32_t u = g32(o + 0x70), cap = g32(o + 0x60), m = cap < u ? cap : u;
        if (m) {
            const uint64_t b = g64(o + 0x58);
            c->x[0] = b, c->x[1] = b + 0x30ull * m, c->x[2] = F + 0x3f, c->x[3] = (uint64_t)(__builtin_clzll(m) * 2) ^ 0x7e;
            c->x[4] = 1, c->x[30] = 0x812efb3cull;
            a64_icall(c, F_SORT);
        }
        mem[o + 0x74 - MEM_BASE] = 0;
    }
    mem[o + 0x88 - MEM_BASE] = 1;
out:
    c->x[0] = r;
    c->x[19] = x19, c->x[20] = x20, c->x[21] = x21, c->x[22] = x22, c->x[23] = x23, c->x[24] = x24, c->x[25] = x25;
    c->x[29] = x29, c->x[30] = x30, c->x[31] = sp0;
    return r;
}

#define X0 (MEM_BASE + 0x1000)
#define X1 (MEM_BASE + 0x2000)
#define X2 (MEM_BASE + 0x3000)
#define VT (MEM_BASE + 0x4000)
#define LIST (MEM_BASE + 0x10000)
#define ITEMS (MEM_BASE + 0x20000)
#define HEAP (MEM_BASE + 0x200000)
#define AL (MEM_BASE + 0x5000)
#define VT2 (MEM_BASE + 0x6000)
#define SP (MEM_BASE + MEM_N - 0x1000)
static uint8_t snap[MEM_N];

static void scene(uint32_t n, uint32_t keys, int stride, int fail, int zeros, int same) {
    for (size_t i = 0; i < 0x400000; i += 8) p64(MEM_BASE + i, rnd());
    p64(VT + 0x10, F_RET), p64(VT + 0x118, F_ALLOC), p64(VT + 0x148, F_SEVEN), p64(VT + 0x150, F_RET), p64(VT + 0x160, F_FLAG);
    p64(X1, VT), p64(X1 + 8, VT + 0x100);
    const uint64_t start = HEAP + 0x40 * (rnd() % 16);
    p64(X1 + 0x108, start), mem[X1 + 0x110 - MEM_BASE] = (uint8_t)rnd();
    p64(X1 + 0x118, fail == 1 ? start : fail == 2 ? start + ((2ull * n + 0x3f) & ~0x3full) + 0x10 : HEAP + 0x180000);
    const uint32_t ni = n * (uint32_t)stride / 8 + 1;
    for (uint32_t j = 0; j < ni; j++) {
        const uint64_t it = ITEMS + 0x40ull * (same && (rnd() & 3) == 0 ? rnd() % ni : j);
        p64(LIST + 8ull * j, it);
        p64(ITEMS + 0x40ull * j, zeros && (rnd() % 4) == 0 ? 0 : 1 + rnd() % keys * 0x9e3779b97f4a7c15ull);
    }
    p64(X2, LIST), p32(X2 + 8, n), p32(X2 + 12, (uint32_t)stride);
}

int main(void) {
    int taken = 0;
    for (cs = 0; cs < 3000; cs++) {
        const uint32_t n = cs % 7 == 0 ? 0 : (uint32_t)(rnd() % (cs % 5 == 0 ? 600 : 60)) + 1;
        const uint32_t keys = (uint32_t)(rnd() % (n + 1)) + 1;
        const int stride = cs % 9 == 0 ? 16 : 8, fail = cs % 11 == 0 ? 1 : cs % 13 == 0 ? 2 : 0;
        scene(n, keys, stride, fail, cs % 3 == 0, cs % 4 == 0);
        Ctx a, b;
        for (int r = 0; r < 32; r++) a.x[r] = rnd();
        a.x[0] = X0, a.x[1] = X1, a.x[2] = X2, a.x[31] = SP;
        b = a;
        memcpy(snap, mem, sizeof mem);
        nlog = 0;
        model(&a);
        Call la[64];
        const int na = nlog;
        memcpy(la, log_, sizeof la);
        static uint8_t ma[MEM_N];
        memcpy(ma, mem, sizeof mem);
        memcpy(mem, snap, sizeof mem);
        nlog = 0;
        const int done = vfx_create_812eed00(&b);
        CHECK(done);
        taken++;
        CHECK(nlog == na);
        for (int k = 0; k < na; k++) {
            CHECK(log_[k].t == la[k].t && log_[k].x29 == la[k].x29 && log_[k].x30 == la[k].x30 && log_[k].sp == la[k].sp);
            CHECK(!memcmp(log_[k].s, la[k].s, sizeof la[k].s));
            const int nx = la[k].t == F_RET && la[k].x[2] == 0x83d22624ull ? 8 : la[k].t == F_ALLOC ? 3 : 1;
            CHECK(!memcmp(log_[k].x, la[k].x, (size_t)nx * 8));
        }
        p64(SP - 0x80 + 0x28, 0), memcpy(ma + (SP - 0x80 + 0x28 - MEM_BASE), A64_PTR(SP - 0x80 + 0x28), 8);
        CHECK(!memcmp(mem, ma, sizeof mem));
        CHECK(b.x[0] == a.x[0]);
        for (int r = 19; r < 32; r++) CHECK(b.x[r] == a.x[r]);
    }
    printf("create: %d calls equal to the model (memory, the allocator's calls, the registers left)\n", taken);

    int taken2 = 0, kept = 0;
    for (cs = 0; cs < 3000; cs++) {
        const uint32_t n = cs % 7 == 0 ? 0 : (uint32_t)(rnd() % (cs % 5 == 0 ? 600 : 60)) + 1;
        const uint32_t keys = (uint32_t)(rnd() % (n + 1)) + 1;
        const int stride = cs % 9 == 0 ? 16 : 8, fail = cs % 11 == 0;
        scene(n, keys, stride, 0, cs % 3 == 0, cs % 4 == 0);
        p64(VT2 + 0x18, F_ALLOC), p64(VT2 + 0x48, F_SEVEN), p64(VT2 + 0x50, F_RET), p64(AL, VT2);
        const uint64_t start = HEAP + 0x40 * (rnd() % 16);
        p64(AL + 0x100, start), p64(AL + 0x110, fail ? start : HEAP + 0x180000);
        const uint32_t k0 = cs % 6 == 0 ? (uint32_t)(rnd() % 3) + 1 : 0;
        kept += k0 != 0;
        p32(X0 + 0x70, k0);
        if (rnd() & 1) p64(X0 + 0x80, 0);
        Ctx a, b;
        for (int r = 0; r < 32; r++) a.x[r] = rnd();
        a.x[0] = X0, a.x[1] = AL, a.x[2] = X2, a.x[31] = SP;
        b = a;
        memcpy(snap, mem, sizeof mem);
        nlog = 0;
        model2(&a);
        Call la[64];
        const int na = nlog;
        memcpy(la, log_, sizeof la);
        static uint8_t ma[MEM_N];
        memcpy(ma, mem, sizeof mem);
        memcpy(mem, snap, sizeof mem);
        nlog = 0;
        const int done = vfx_create_812ef8c0(&b);
        CHECK(done);
        taken2++;
        CHECK(nlog == na);
        for (int k = 0; k < na; k++) {
            CHECK(log_[k].t == la[k].t && log_[k].x29 == la[k].x29 && log_[k].x30 == la[k].x30 && log_[k].sp == la[k].sp);
            CHECK(!memcmp(log_[k].s, la[k].s, sizeof la[k].s));
            const int nx = la[k].t == F_RET && la[k].x[2] == 0x83d22624ull ? 8 : la[k].t == F_ALLOC ? 3 : 1;
            CHECK(!memcmp(log_[k].x, la[k].x, (size_t)nx * 8));
        }
        p64(SP - 0x70 + 0x28, 0), memcpy(ma + (SP - 0x70 + 0x28 - MEM_BASE), A64_PTR(SP - 0x70 + 0x28), 8);
        CHECK(!memcmp(mem, ma, sizeof mem));
        CHECK(b.x[0] == a.x[0]);
        for (int r = 19; r < 32; r++) CHECK(b.x[r] == a.x[r]);
    }
    printf("entries: %d calls equal to the model (%d with a kept count already set)\n", taken2, kept);
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="clang")
    a = p.parse_args()
    cc = shutil.which(a.cc) or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="vfx-create-") as tmp:
        tmp = Path(tmp)
        (tmp / "vfx_create_test.h").write_text(HEADER, encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        r = subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-DVFX_CREATE_TEST", "-I", str(tmp),
                            str(tmp / "fixture.c"), str(ROOT / "host" / "vfx_create.c"), "-o", str(exe)],
                           capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: the build:\n" + r.stderr)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        if r.returncode:
            raise SystemExit("FAIL:\n" + r.stderr)
        print("PASS")


if __name__ == "__main__":
    main()
