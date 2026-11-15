// (longshot, ProvokingFirst) gpu/vk/provoking.h on the CPU: tests/test_provoking_first.py builds and runs it. No GPU.
#include "provoking.h"

#include <cstdio>
#include <cstdlib>

static long checks = 0, failures = 0;
#define CHECK(c)                                                                \
    do {                                                                        \
        checks++;                                                               \
        if (!(c)) {                                                             \
            failures++;                                                         \
            if (failures <= 20) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                                       \
    } while (0)

using namespace provoking;

static void classes() {
    const Topo want[] = {Topo::Points, Topo::Lines, Topo::LineStrip, Topo::Tris, Topo::TriStrip, Topo::TriFan, Topo::LinesAdj,
                         Topo::LineStripAdj, Topo::TrisAdj, Topo::TriStripAdj, Topo::Patches};
    for (uint32_t v = 0; v <= 10; v++) {
        CHECK(topo_of(v, false) == want[v]);
        CHECK(topo_of(v, true) == Topo::Quads);
        CHECK(adjacency(want[v]) == (v >= 6 && v <= 9));
    }
    for (int m = 0; m < 2; m++)
        for (int f = 0; f < 2; f++)
            for (int i = 0; i < 2; i++)
                for (int c = 0; c < 2; c++) {
                    const Kind k = kind_of(m, f, i, c);
                    CHECK(k == (m ? (f ? Kind::MeshFallback : Kind::Mesh) : c ? Kind::Count : i ? Kind::Indirect : Kind::Direct));
                }
    for (int t = 0; t < kTopos; t++) CHECK(topo_name((Topo)t)[0] != '?');
    for (int k = 0; k < kKinds; k++) CHECK(kind_name((Kind)k)[0] != '?');
    CHECK(raster_rank(0x8) == 2 && raster_rank(0x4) == 1 && raster_rank(0x1) == 0 && raster_rank(0x80) == 0);
    CHECK(raster_rank(0x2) == -1 && raster_rank(0x10) == -1 && raster_rank(0x20) == -1 && raster_rank(0x40) == -1);
}

static void needs() {
    for (uint32_t flat = 0; flat < 16; flat++)
        for (uint32_t stored = 0; stored < 16; stored++)
            for (int layer = 0; layer < 2; layer++) {
                const uint8_t n = need(flat << 7, stored << 7, layer);
                CHECK(((n & kFlat) != 0) == ((flat & stored) != 0));
                CHECK(((n & kLayer) != 0) == (layer != 0));
                CHECK(counted(true, n) == false);
                CHECK(counted(false, n) == (n != 0));
            }
    // generics: every single bit of the 512, and runs of components
    for (uint32_t b = 0; b < 512; b++) {
        std::bitset<512> m;
        m.set(b);
        const uint32_t want = b >= 32 && b < 160 ? 1u << ((b - 32) / 4) : 0u;
        CHECK(generics(m) == want);
    }
    uint32_t seed = 12345;
    for (int r = 0; r < 20000; r++) {
        std::bitset<512> m;
        uint32_t want = 0;
        for (uint32_t b = 0; b < 512; b++) {
            seed = seed * 1103515245u + 12345u;
            if ((seed >> 16) % 23 == 0) {
                m.set(b);
                if (b >= 32 && b < 160) want |= 1u << ((b - 32) / 4);
            }
        }
        CHECK(generics(m) == want);
    }
}

int main() {
    classes();
    needs();
    std::printf("%ld checks, %ld failures\n", checks, failures);
    std::printf(failures ? "FAILED\n" : "ALL PASS\n");
    return failures ? 1 : 0;
}
