/* (longshot) KTX2 images of texture packs: host/ktx2_decode.h says what is taken. The container is Khronos' KTX 2.0
   (its identifier, a fixed header, the level index), read with every offset and size checked against the file. */
#include "ktx2_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static uint8_t *no(char *why, size_t cap, const char *what) {
    if (why && cap) snprintf(why, cap, "%s", what);
    return NULL;
}

uint8_t *ktx2_decode_rgba(const uint8_t *d, size_t n, uint32_t max_side, uint32_t *w, uint32_t *h, char *why, size_t cap) {
    static const uint8_t id[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    if (!d || n < 104 || memcmp(d, id, 12)) return no(why, cap, "not a KTX2 file");
    const uint32_t format = rd32(d + 12), width = rd32(d + 20), height = rd32(d + 24), depth = rd32(d + 28);
    const uint32_t layers = rd32(d + 32), faces = rd32(d + 36), super = rd32(d + 44);
    /* bytes a pixel, and where R, G, B, A are in one (-1: not there) */
    int bpp = 0, at[4] = {-1, -1, -1, -1};
    switch (format) {
    case 9: case 15: bpp = 1, at[0] = 0; break;                                     /* R8 */
    case 16: case 22: bpp = 2, at[0] = 0, at[1] = 1; break;                         /* R8G8 */
    case 23: case 29: bpp = 3, at[0] = 0, at[1] = 1, at[2] = 2; break;              /* R8G8B8 */
    case 30: case 36: bpp = 3, at[0] = 2, at[1] = 1, at[2] = 0; break;              /* B8G8R8 */
    case 37: case 43: bpp = 4, at[0] = 0, at[1] = 1, at[2] = 2, at[3] = 3; break;   /* R8G8B8A8 */
    case 44: case 50: bpp = 4, at[0] = 2, at[1] = 1, at[2] = 0, at[3] = 3; break;   /* B8G8R8A8 */
    case 0: return no(why, cap, "a Basis Universal (or other undefined-format) KTX2 file: only uncompressed 8-bit formats are taken");
    default: return no(why, cap, "a KTX2 format that is not taken (BC, ASTC, 16-bit or float): use an uncompressed 8-bit one");
    }
    if (super) return no(why, cap, "a supercompressed KTX2 file (Zstandard, ZLIB or Basis): write it without supercompression");
    if (depth > 1 || layers > 1 || faces != 1) return no(why, cap, "a KTX2 array, cube map or 3D image: only one 2D image is taken");
    if (!width || !height) return no(why, cap, "a KTX2 image of no size");
    if (!max_side) max_side = 8192;
    if (width > max_side || height > max_side) return no(why, cap, "a KTX2 image larger than the largest side taken");
    /* level 0: the first entry of the level index, after the 80-byte header */
    const uint64_t off = rd64(d + 80), len = rd64(d + 88);
    const uint64_t need = (uint64_t)width * height * (uint64_t)bpp;
    if (len < need || off > n || n - off < need) return no(why, cap, "a damaged KTX2 file: its first level lies past its end");
    uint8_t *px = (uint8_t *)malloc((size_t)width * height * 4);
    if (!px) return no(why, cap, "out of memory");
    const uint8_t *s = d + off;
    for (uint64_t i = 0; i < (uint64_t)width * height; i++, s += bpp) {
        uint8_t *o = px + i * 4;
        for (int c = 0; c < 4; c++) o[c] = at[c] >= 0 ? s[at[c]] : c == 3 ? 255 : 0;
    }
    *w = width, *h = height;
    return px;
}
