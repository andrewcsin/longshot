/* host/png_decode.c on one file: png_decode_test <in.png> <max side> <out.rgba>. Prints "ok <w> <h>" and writes the pixels, or
   "refused: <why>". tests/test_png_decode.py makes the files */
#include <stdio.h>
#include <stdlib.h>
#include "png_decode.h"

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = (unsigned char *)malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) return 2;
    fclose(f);
    uint32_t w = 7, h = 7;
    char why[200] = "";
    uint8_t *px = png_decode_rgba(b, (size_t)n, (uint32_t)atoi(argv[2]), &w, &h, why, sizeof why);
    free(b);
    if (!px) {
        if (!why[0]) return 3;   /* (a refusal always says why) */
        printf("refused: %s\n", why);
        return 0;
    }
    FILE *o = fopen(argv[3], "wb");
    if (!o || fwrite(px, 4, (size_t)w * h, o) != (size_t)w * h) return 2;
    fclose(o);
    free(px);
    printf("ok %u %u\n", w, h);
    return 0;
}
