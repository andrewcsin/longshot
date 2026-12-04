/* gpu/proc/rp_font_pack.h: the builder's fonts' pack read back (the layout render_proc.rs font_pack writes and its unit
   test checks byte by byte), and malformed packs refused without a read past them; run under ASan and UBSan by
   tests/test_rp_font_pack.py. */
#include "rp_font_pack.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

static uint8_t *exact(const uint8_t *p, size_t n) {   /* (its own allocation: ASan sees a read past it) */
    uint8_t *c = (uint8_t *)malloc(n ? n : 1);
    memcpy(c, p, n);
    return c;
}

int main(void) {
    /* the Rust unit test's pack: Pack/ZsDic.pack.zs = {1,2,3}, Font2/Scalable/A.bfotf.zs = 9 x 9 */
    uint8_t good[128] = {0};
    memcpy(good, "LSFONTS1", 8);
    uint64_t w;
    w = 2, memcpy(good + 8, &w, 8);
    w = 18, memcpy(good + 16, &w, 8);
    w = 3, memcpy(good + 24, &w, 8);
    memcpy(good + 32, "Pack/ZsDic.pack.zs", 18);
    good[56] = 1, good[57] = 2, good[58] = 3;
    w = 25, memcpy(good + 64, &w, 8);
    w = 9, memcpy(good + 72, &w, 8);
    memcpy(good + 80, "Font2/Scalable/A.bfotf.zs", 25);
    memset(good + 112, 9, 9);
    const size_t n = 128;
    uint8_t *p = exact(good, n);
    uint64_t size;
    const uint8_t *f = rp_font_pack_find(p, n, "Pack/ZsDic.pack.zs", &size);
    CHECK(f && size == 3 && f[0] == 1 && f[2] == 3);
    f = rp_font_pack_find(p, n, "Font2/Scalable/A.bfotf.zs", &size);
    CHECK(f && size == 9 && f[8] == 9);
    CHECK(!rp_font_pack_find(p, n, "Font2/Scalable/B.bfotf.zs", &size) && size == 0);
    CHECK(!rp_font_pack_find(p, n, "Pack/ZsDic.pack.z", &size));   /* (a prefix of a name is not the name) */
    free(p);
    /* malformed: each refused, nothing read past the pack */
    for (size_t cut = 0; cut < n; cut++) {   /* every length short of whole */
        p = exact(good, cut);
        rp_font_pack_find(p, cut, "Font2/Scalable/A.bfotf.zs", &size);
        free(p);
    }
    uint8_t bad[128];
    memcpy(bad, good, n), bad[0] = 'X';
    p = exact(bad, n);
    CHECK(!rp_font_pack_find(p, n, "Pack/ZsDic.pack.zs", &size));
    free(p);
    memcpy(bad, good, n), w = 1000, memcpy(bad + 8, &w, 8);   /* (more files than the pack holds) */
    p = exact(bad, n);
    CHECK(!rp_font_pack_find(p, n, "Nope", &size));
    free(p);
    memcpy(bad, good, n), w = ~0ull, memcpy(bad + 24, &w, 8);   /* (a length past everything) */
    p = exact(bad, n);
    CHECK(!rp_font_pack_find(p, n, "Font2/Scalable/A.bfotf.zs", &size));
    free(p);
    memcpy(bad, good, n), w = ~0ull - 3, memcpy(bad + 16, &w, 8);   /* (a name length that wraps when padded) */
    p = exact(bad, n);
    CHECK(!rp_font_pack_find(p, n, "Font2/Scalable/A.bfotf.zs", &size));
    free(p);
    memcpy(bad, good, n), w = 120, memcpy(bad + 72, &w, 8);   /* (the last file's data past the end) */
    p = exact(bad, n);
    CHECK(!rp_font_pack_find(p, n, "Font2/Scalable/A.bfotf.zs", &size));
    free(p);
    /* random packs: never a read past them */
    uint64_t x = 0x1234567;
    for (int r = 0; r < 200000; r++) {
        uint8_t q[256];
        const size_t m = 16 + (size_t)(x % 240);
        memcpy(q, good, 16);
        for (size_t i = 16; i < m; i++) x ^= x << 13, x ^= x >> 7, x ^= x << 17, q[i] = (uint8_t)(x % 5 ? x : 0);
        q[8] = (uint8_t)(x % 6), memset(q + 9, 0, 7);
        p = exact(q, m);
        const uint8_t *g = rp_font_pack_find(p, m, "Pack/ZsDic.pack.zs", &size);
        CHECK(!g || (g >= p && size <= m && g + size <= p + m));
        free(p);
    }
    printf("ok rp_font_pack: the builder's layout read back, malformed and random packs refused in bounds\n");
    return 0;
}
