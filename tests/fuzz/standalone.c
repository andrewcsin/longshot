/* The fuzzers' own loop where clang's libFuzzer is not there (gcc, MSVC, a clang without it): N inputs, each random or a
   mutation of the last one kept (bytes flipped, words set to edge values, a piece cut or repeated), fed to the fuzzer's
   LLVMFuzzerTestOneInput; any file named on the command line is run first. Deterministic for a seed.
       <fuzzer> [-runs=N] [-seed=S] [files...] */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
#endif
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static uint64_t rng;
static uint64_t next(void) { rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17; return rng; }

int main(int argc, char **argv) {
    long runs = 100000;
    rng = 0x9E3779B97F4A7C15ull;
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "-runs=", 6)) runs = atol(argv[i] + 6);
        else if (!strncmp(argv[i], "-seed=", 6)) rng ^= strtoull(argv[i] + 6, NULL, 0) * 0x2545F4914F6CDD1Dull;
        else if (argv[i][0] != '-') {
            FILE *f = fopen(argv[i], "rb");
            if (!f) continue;
            static uint8_t buf[1 << 20];
            const size_t n = fread(buf, 1, sizeof buf, f);
            fclose(f);
            uint8_t *c = (uint8_t *)malloc(n ? n : 1);
            memcpy(c, buf, n);
            LLVMFuzzerTestOneInput(c, n);
            free(c);
        }
    }
    static uint8_t last[8192];
    size_t last_n = 0;
    static const uint64_t edges[] = {0, 1, 7, 8, 0x7F, 0xFF, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x100000000ull,
                                     0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull, ~0ull, 0x5A5A5A5A5A5A0000ull};
    for (long r = 0; r < runs; r++) {
        uint8_t in[8192];
        size_t n;
        if (!last_n || next() % 4 == 0) {   /* fresh: random bytes, a random length, words often an edge value */
            n = 65 + next() % (next() % 8 ? 512 : 8000);
            for (size_t i = 0; i < n; i += 8) {
                uint64_t w = next() % 3 ? next() : edges[next() % (sizeof edges / sizeof edges[0])] + (next() % 3);
                if (next() % 4 == 0) w &= 0xFFFF;
                memcpy(in + i, &w, n - i < 8 ? n - i : 8);
            }
        } else {   /* a mutation of the last */
            n = last_n;
            memcpy(in, last, n);
            for (int k = 1 + (int)(next() % 8); k > 0; k--) {
                const size_t at = next() % n;
                switch (next() % 5) {
                case 0: in[at] ^= (uint8_t)(1u << (next() % 8)); break;
                case 1: in[at] = (uint8_t)next(); break;
                case 2:
                    if (at + 8 <= n) { const uint64_t w = edges[next() % (sizeof edges / sizeof edges[0])]; memcpy(in + at, &w, 8); }
                    break;
                case 3: if (n > 66) n = 65 + next() % (n - 65); break;   /* cut */
                default:   /* a piece repeated */
                    if (n < sizeof in - 64) { const size_t k2 = next() % 64; memmove(in + at + k2, in + at, n - at); n += k2; }
                }
            }
        }
        uint8_t *c = (uint8_t *)malloc(n);   /* (exactly its size: ASan sees a read past it) */
        memcpy(c, in, n);
        LLVMFuzzerTestOneInput(c, n);
        free(c);
        if (next() % 2) memcpy(last, in, n), last_n = n;
    }
    printf("standalone: %ld runs, no crash\n", runs);
    return 0;
}
