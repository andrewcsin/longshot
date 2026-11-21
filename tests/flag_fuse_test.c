/* tests/test_flag_fuse.py's driver: nx2/flag_fuse.py's flags and fused conditions against suyu's (flag_formulas.h), and
   lifted functions with the switch on (over suyu's V, over #1871's) against the switch off, and on with main's locals
   against off with them (flag_lifted.h). The edge operands are flag_formulas.h's edge[]. */
#include <stdio.h>
#include <stdlib.h>
#include "a64.h"

void a64_trap(Ctx *A64_NOESC c, uint64_t pc, uint32_t insn) { c->pc = pc ^ insn; }

#include "flag_formulas.h"
#include "flag_lifted.h"

static uint64_t s = 0x9E3779B97F4A7C15ull;
static uint64_t next(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
#define nedge ((int)(sizeof edge / sizeof edge[0]))   /* (flag_formulas.h: tests/test_flag_fuse.py's EDGES) */
/* (FCMP operands: zeros, ones, infinities, quiet and signalling NaNs, subnormals, the smallest and largest normals) */
static const uint32_t fedge32[] = { 0, 0x80000000u, 0x3f800000u, 0xbf800000u, 0x7f800000u, 0xff800000u, 0x7fc00000u,
                                    0x7f800001u, 0xffc00001u, 0x00000001u, 0x80000001u, 0x007fffffu, 0x00800000u,
                                    0x7f7fffffu, 0x3f800001u, 0x40000000u };
static const uint64_t fedge64[] = { 0, 0x8000000000000000ull, 0x3ff0000000000000ull, 0xbff0000000000000ull,
                                    0x7ff0000000000000ull, 0xfff0000000000000ull, 0x7ff8000000000000ull,
                                    0x7ff0000000000001ull, 1, 0x8000000000000001ull, 0x000fffffffffffffull,
                                    0x0010000000000000ull, 0x7fefffffffffffffull, 0x3ff0000000000001ull,
                                    0x4000000000000000ull, 0xc000000000000000ull };
static uint64_t pick(void) {   /* (half near an edge, a quarter small, a quarter anything) */
    const uint64_t r = next();
    switch (r & 3) {
    case 0: case 1: return edge[(r >> 8) % nedge] + (uint64_t)((int64_t)(r >> 40 & 7) - 3);
    case 2: return r >> 60;
    default: return next();
    }
}

static long bad;

static void check(const char *what, uint64_t a, uint64_t b, int ok) {
    if (!ok && bad++ < 20) printf("  %s: a=%016llx b=%016llx\n", what, (unsigned long long)a, (unsigned long long)b);
}

static void formulas(uint64_t a, uint64_t b) {
    Ctx co, cn;
    int o1[14], o2[14];
#define ONE(tag) \
    memset(&co, 0, sizeof co); memset(&cn, 0, sizeof cn); \
    old_##tag(&co, a, b); new_##tag(&cn, a, b); \
    check(#tag " flags", a, b, co.n == cn.n && co.z == cn.z && co.c == cn.c && co.v == cn.v); \
    old_conds(&co, o1); fused_##tag(a, b, o2); \
    for (int k = 0; k < 14; k++) check(#tag " cond", a, b, !o1[k] == !o2[k]);
    FORMULAS(ONE)
#undef ONE
}

int main(void) {
    long n = 0;
    for (int i = 0; i < nedge; i++)
        for (int j = 0; j < nedge; j++, n++) formulas(edge[i], edge[j]);
    for (long i = 0; i < 4000000; i++, n++) formulas(pick(), pick());
    for (int fl = 0; fl < 16; fl++) {   /* (a CCMP's immediate NZCV) */
        Ctx c;
        int o[14];
        memset(&c, 0, sizeof c);
        c.n = fl >> 3 & 1; c.z = fl >> 2 & 1; c.c = fl >> 1 & 1; c.v = fl & 1;
        old_conds(&c, o);
        for (int k = 0; k < 14; k++) check("cond_const", (uint64_t)fl, (uint64_t)k, !o[k] == !cond_const_table[fl][k]);
    }
    printf("formulas: %ld operand pairs x 4 ops, %ld mismatches\n", n, bad);
    long runs = 0, before = bad;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (int t = 0; t < 300; t++) {
            Ctx init, a, b;
            memset(&init, 0, sizeof init);
            for (int r = 0; r < 31; r++) init.x[r] = next();
            for (int r = 1; r <= 6; r++) init.x[r] = t < nedge * 4 && r <= 4 ? edge[(t + r * (t / nedge)) % nedge] : pick();
            init.x[31] = 0x10000000;
            const uint64_t fl = next();
            init.n = fl & 1; init.z = fl >> 1 & 1; init.c = fl >> 2 & 1; init.v = fl >> 3 & 1;
            if (!strncmp(cases[i].name, "fcmp", 4)) {   /* (every pair of edges once, both widths, FZ on and off) */
                for (int r = 0; r < 3; r++) {
                    const int e = r == 0 ? t % 16 : r == 1 ? t / 16 % 16 : (int)(next() % 16);
                    init.vreg[r][0] = t >= 256 ? next() : strstr(cases[i].name, "_d") ? fedge64[e] : fedge32[e];
                    init.vreg[r][1] = 0;
                }
                init.fpcr = next() & 1 ? 1ull << 24 : 0;
                init.fpsr = next() & 0x9f;
            }
            if (!strncmp(cases[i].name, "ff_", 3)) {   /* (fast float regions: normal floats, now and then an edge) */
                for (int r = 0; r < 3; r++) {
                    const uint64_t f = next();
                    init.vreg[r][0] = t % 16 == 15 ? fedge32[f % 16]
                                                   : (f & 0x807fffffu) | (uint32_t)(126 + (f >> 32) % 3) << 23;
                    init.vreg[r][1] = 0;
                }
                init.fpcr = next() & 1 ? 1ull << 24 : 0;
                init.fpsr = (next() & 0x8f) | (t % 8 ? 16u : 0u);   /* (IXC: the region's gate open) */
            }
            void (*const ways[3])(Ctx *) = { cases[i].on, cases[i].subv, cases[i].local };
            void (*const refs[3])(Ctx *) = { cases[i].off, cases[i].off, cases[i].local_off };   /* (only fusion differs) */
            static const char *const way_names[3] = { "on", "subv", "local" };
            for (int w = 0; w < 3; w++) {
                memcpy(&a, &init, sizeof init);
                refs[w](&a);
                memcpy(&b, &init, sizeof init);
                ways[w](&b);
                if (!cases[i].trap) {   /* (a return: NZCV is dead, AAPCS64) */
                    b.n = a.n; b.z = a.z; b.c = a.c; b.v = a.v;
                }
                runs++;
                if (memcmp(&a, &b, sizeof a) && bad++ < 40) {
                    printf("  %s (%s): x1=%016llx x2=%016llx x3=%016llx x4=%016llx: x0 %llx/%llx nzcv %d%d%d%d/%d%d%d%d\n",
                           cases[i].name, way_names[w], (unsigned long long)init.x[1], (unsigned long long)init.x[2],
                           (unsigned long long)init.x[3], (unsigned long long)init.x[4], (unsigned long long)a.x[0],
                           (unsigned long long)b.x[0], a.n, a.z, a.c, a.v, b.n, b.z, b.c, b.v);
                }
            }
        }
    }
    printf("lifted: %ld runs of %d functions, %ld mismatches\n", runs, (int)(sizeof cases / sizeof cases[0]), bad - before);
    return bad ? 1 : 0;
}
