/* (longshot) A one-texture BNTX file of the Switch 2's: host/bntx_write.h has the rules. */
#include "bntx_write.h"
#include "../third_party/bc7enc/bc7enc.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int say(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, cap, fmt, ap);
        va_end(ap);
    }
    return 0;
}

int bntx_format_block(uint32_t format, uint32_t *bw, uint32_t *bh, uint32_t *bytes) {
    const uint32_t ch = format >> 8;
    uint32_t w = 1, h = 1, b = 0;
    switch (ch) {
    case 0x02: b = 1; break;
    case 0x09: b = 2; break;
    case 0x0B: case 0x0C: b = 4; break;
    case 0x1A: case 0x1D: w = h = 4, b = 8; break;
    case 0x1B: case 0x1C: case 0x1E: case 0x1F: case 0x20: w = h = 4, b = 16; break;
    default:
        if (ch >= 0x2D && ch <= 0x3A) {   /* ASTC 4x4 to 12x12, in nn::gfx's order */
            static const uint8_t sizes[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6},
                                                 {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
            w = sizes[ch - 0x2D][0], h = sizes[ch - 0x2D][1], b = 16;
        }
    }
    if (bw) *bw = w;
    if (bh) *bh = h;
    if (bytes) *bytes = b;
    return b != 0;
}

static uint32_t side(uint32_t s, uint32_t level) { return s >> level ? s >> level : 1; }

/* NVN's lowering of a block height to a level's rows (host/nvn_layout.c adj_tile: the unit 8 rows a GOB) */
static uint32_t level_bh(uint32_t bh, uint64_t rows) {
    if (!bh) return 0;
    uint64_t x = 8ull << (bh - 1);
    if (x >= rows)
        while (--bh) {
            x >>= 1;
            if (x < rows) break;
        }
    return bh;
}

int bntx_layout(uint32_t format, uint32_t width, uint32_t height, uint32_t levels, uint32_t bh_log2, BntxLayout *o) {
    uint32_t bw, bhp, bytes;
    if (!o || !bntx_format_block(format, &bw, &bhp, &bytes) || !width || !height || width > 16384 || height > 16384 ||
        !levels || levels > BNTX_MAX_LEVELS || bh_log2 > 5)
        return 0;
    memset(o, 0, sizeof *o);
    o->levels = levels;
    uint64_t off = 0;
    for (uint32_t l = 0; l < levels; l++) {
        const uint64_t cols = (side(width, l) + bw - 1) / bw, rows = (side(height, l) + bhp - 1) / bhp;
        const uint32_t b = level_bh(bh_log2, rows);
        const uint64_t gx = (cols * bytes + 63) / 64, block_rows = 8ull << b;
        o->offset[l] = off, o->bh[l] = b;
        o->size[l] = gx * ((rows + block_rows - 1) / block_rows) * (512ull << b);
        off += o->size[l];
    }
    o->total = off;
    return 1;
}

uint32_t bntx_auto_block_height(uint32_t format, uint32_t height) {
    uint32_t bw, bh, bytes;
    if (!bntx_format_block(format, &bw, &bh, &bytes)) return 0;
    const uint64_t rows = (height + bh - 1) / bh, gobs = (rows + rows / 2) / 8;
    return gobs >= 16 ? 4 : gobs >= 8 ? 3 : gobs >= 4 ? 2 : gobs >= 2 ? 1 : 0;
}

/* a byte's place in a block-linear level (x in bytes, y in rows of blocks): the Switch 2's GOB */
static uint64_t gob_offset(uint64_t x, uint64_t y, uint32_t gobs, uint64_t pitch) {
    const uint64_t a = (y / (8 * gobs)) * 512 * gobs * pitch + (x / 64) * 512 * gobs + (y % (8 * gobs) / 8) * 512;
    return a + ((((x & 63) >> 5) << 8) | (((y & 7) >> 2) << 7) | (((x & 31) >> 4) << 6) | (((y >> 1) & 1) << 5) |
                ((y & 1) << 4) | (x & 15));
}

void bntx_swizzle(const uint8_t *linear, uint32_t cols, uint32_t rows, uint32_t bytes, uint32_t bh_log2, uint8_t *out,
                  uint64_t out_size) {
    memset(out, 0, (size_t)out_size);
    const uint64_t pitch = ((uint64_t)cols * bytes + 63) / 64;
    const uint32_t gobs = 1u << bh_log2;
    for (uint32_t y = 0; y < rows; y++)
        for (uint64_t x = 0; x < (uint64_t)cols * bytes; x += bytes) {
            /* (a block's bytes go together: a block of 1 to 16 bytes never crosses a GOB's 16-byte unit) */
            const uint64_t at = gob_offset(x, y, gobs, pitch);
            if (at + bytes <= out_size) memcpy(out + at, linear + (uint64_t)y * cols * bytes + x, bytes);
        }
}

/* ---- the file */
static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void w64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t r16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t r32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t r64(const uint8_t *p) { return r32(p) | (uint64_t)r32(p + 4) << 32; }

/* the bit of a dictionary key the game's radix tree tests (nn::util::ResDic): bit i is bit i % 8 of the key's byte
   len - 1 - i / 8. A one-key tree's node tests the key's first set bit */
static int first_bit(const char *key) {
    const size_t n = strlen(key);
    for (size_t i = 0; i < n * 8; i++)
        if (((unsigned char)key[n - 1 - i / 8] >> (i % 8)) & 1) return (int)i;
    return -1;
}

enum { NX = 0x20, POOL = 0x58, INFO = 0x198, STR = 0x1a0, NAME = 0x1b8, BRTD = 0xff0, DATA = 0x1000, BRTI_HEAD = 0xa0 };

int bntx_write_tiled(const char *name, uint32_t format, uint32_t width, uint32_t height, uint32_t levels, uint32_t bh_log2,
                     const uint8_t comp[4], const uint8_t *data, uint64_t data_n, uint8_t **out, size_t *out_n, char *why,
                     size_t why_cap) {
    BntxLayout L;
    const size_t nl = name ? strlen(name) : 0;
    if (!nl || nl > BNTX_NAME_MAX || first_bit(name) < 0) return say(why, why_cap, "a texture's name is 1 to %d bytes", BNTX_NAME_MAX);
    if (!bntx_layout(format, width, height, levels, bh_log2, &L)) return say(why, why_cap, "a texture of format %#x, %ux%u, %u levels is not one this writes", format, width, height, levels);
    if (data_n != L.total) return say(why, why_cap, "the texture's data is %llu bytes, not its layout's %llu", (unsigned long long)data_n, (unsigned long long)L.total);
    const uint64_t dic = (NAME + 2 + nl + 1 + 7) & ~7ull, brti = dic + 8 + 2 * 16, mips = brti + BRTI_HEAD + 0x200;
    const uint64_t rlt = (DATA + L.total + 0xfff) & ~0xfffull;
    const int single = levels == 1;
    const uint64_t nent = 4 + (single ? 1 : 2), size = rlt + 0x10 + 2 * 0x18 + nent * 8;
    if (mips + 8 * levels > BRTD) return say(why, why_cap, "a texture's name is too long");
    uint8_t *b = (uint8_t *)calloc(1, (size_t)size);
    if (!b) return say(why, why_cap, "out of memory");
    /* the header */
    memcpy(b, "BNTX", 4);
    w32(b + 8, 0x00040101);   /* (4.1.1) */
    w16(b + 0xc, 0xfeff), b[0xe] = 0x0c, b[0xf] = 0x40;
    w32(b + 0x10, NAME + 2), w16(b + 0x16, STR), w32(b + 0x18, (uint32_t)rlt), w32(b + 0x1c, (uint32_t)size);
    memcpy(b + NX, "Ounc", 4);
    w32(b + NX + 4, 1), w64(b + NX + 8, INFO), w64(b + NX + 0x10, BRTD), w64(b + NX + 0x18, dic), w64(b + NX + 0x20, POOL);
    w64(b + INFO, brti);
    /* the strings: an empty one in the count's padding (the dictionary's root), then the name */
    memcpy(b + STR, "_STR", 4);
    w32(b + STR + 4, (uint32_t)(brti - STR)), w64(b + STR + 8, brti - STR), w32(b + STR + 0x10, 1);
    w16(b + NAME, (uint32_t)nl), memcpy(b + NAME + 2, name, nl);
    memcpy(b + dic, "_DIC", 4);
    w32(b + dic + 4, 1);
    w32(b + dic + 8, 0xffffffffu), w16(b + dic + 12, 1), w16(b + dic + 14, 0), w64(b + dic + 16, STR + 0x14);
    w32(b + dic + 24, (uint32_t)first_bit(name)), w16(b + dic + 28, 0), w16(b + dic + 30, 1), w64(b + dic + 32, NAME);
    /* the texture */
    uint8_t *t = b + brti;
    memcpy(t, "BRTI", 4);
    w32(t + 4, (uint32_t)(BRTD - brti)), w64(t + 8, BRTD - brti);
    t[0x10] = 0x09, t[0x11] = 2;   /* (flags as the game's files have them; 2D) */
    w16(t + 0x16, levels);
    w32(t + 0x18, 1), w32(t + 0x1c, format), w32(t + 0x20, 0x21);
    w32(t + 0x24, width), w32(t + 0x28, height), w32(t + 0x2c, 1), w32(t + 0x30, 1);
    w32(t + 0x34, bh_log2), w32(t + 0x38, 0x000100c9);
    w32(t + 0x50, (uint32_t)L.total), w32(t + 0x54, 0x200);
    memcpy(t + 0x58, comp, 4);
    t[0x5c] = 1;   /* (a 2D view) */
    w64(t + 0x60, NAME), w64(t + 0x68, NX), w64(t + 0x70, mips), w64(t + 0x80, brti + BRTI_HEAD), w64(t + 0x88, brti + BRTI_HEAD + 0x100);
    for (uint32_t l = 0; l < levels; l++) w64(b + mips + 8 * l, DATA + L.offset[l]);
    memcpy(b + BRTD, "BRTD", 4);
    w64(b + BRTD + 8, rlt - BRTD);
    memcpy(b + DATA, data, (size_t)L.total);
    /* the relocation table: the pointers below the data (section 0) and into it (section 1), as the game's files group them */
    uint8_t *r = b + rlt;
    memcpy(r, "_RLT", 4);
    w32(r + 4, (uint32_t)rlt), w32(r + 8, 2);
    w32(r + 0x18, 0), w32(r + 0x1c, (uint32_t)(mips + 8 * levels)), w32(r + 0x20, 0), w32(r + 0x24, 4);
    w32(r + 0x30, BRTD), w32(r + 0x34, (uint32_t)(rlt - BRTD)), w32(r + 0x38, 4), w32(r + 0x3c, single ? 1 : 2);
    uint8_t *e = r + 0x40;
#define ENTRY(at, structs, offsets, pad) (w32(e, (uint32_t)(at)), w16(e + 4, structs), e[6] = (uint8_t)(offsets), e[7] = (uint8_t)(pad), e += 8)
    ENTRY(NX + 8, 2, 1, (INFO - NX - 8) / 8 - 1);
    ENTRY(NX + 0x18, 2, 2, (brti + 0x80 - NX - 0x18) / 8 - 2);
    ENTRY(dic + 16, 2, 1, 1);
    ENTRY(brti + 0x60, 1, 3, 0);
    if (single) ENTRY(NX + 0x10, 2, 1, (mips - NX - 0x10) / 8 - 1);
    else {
        ENTRY(NX + 0x10, 1, 1, 0);
        ENTRY(mips, 1, levels, 0);
    }
#undef ENTRY
    *out = b, *out_n = (size_t)size;
    return 1;
}

/* ---- from an image */
static float srgb_to_linear[256];
static uint8_t linear_to_srgb(float v) {
    v = v <= 0 ? 0 : v >= 1 ? 1 : v;
    const float s = v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
    return (uint8_t)(s * 255.0f + 0.5f);
}
/* (filled once, by whichever thread comes first, the others waiting for the whole: this table and bc7enc's own) */
static void tables(void) {
    static int state;   /* (__atomic) 0 not filled, 1 being filled, 2 filled */
    if (__atomic_load_n(&state, __ATOMIC_ACQUIRE) == 2) return;
    int expect = 0;
    if (__atomic_compare_exchange_n(&state, &expect, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < 256; i++) {
            const float c = i / 255.0f;
            srgb_to_linear[i] = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
        }
        bc7enc_compress_block_init();
        __atomic_store_n(&state, 2, __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&state, __ATOMIC_ACQUIRE) != 2) {}
}

/* the level below an image: each pixel the mean of the 2x2 above it (an odd side's last row or column taken once) */
static void halve(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst, int srgb) {
    const uint32_t dw = w > 1 ? w / 2 : 1, dh = h > 1 ? h / 2 : 1;
    for (uint32_t y = 0; y < dh; y++)
        for (uint32_t x = 0; x < dw; x++) {
            const uint32_t x0 = w > 1 ? 2 * x : 0, y0 = h > 1 ? 2 * y : 0, x1 = w > 1 ? x0 + 1 : x0, y1 = h > 1 ? y0 + 1 : y0;
            const uint8_t *p[4] = {src + 4 * ((size_t)y0 * w + x0), src + 4 * ((size_t)y0 * w + x1), src + 4 * ((size_t)y1 * w + x0),
                                   src + 4 * ((size_t)y1 * w + x1)};
            uint8_t *d = dst + 4 * ((size_t)y * dw + x);
            for (int c = 0; c < 4; c++) {
                if (srgb && c < 3) {
                    const float v = (srgb_to_linear[p[0][c]] + srgb_to_linear[p[1][c]] + srgb_to_linear[p[2][c]] + srgb_to_linear[p[3][c]]) / 4;
                    d[c] = linear_to_srgb(v);
                } else {
                    d[c] = (uint8_t)((p[0][c] + p[1][c] + p[2][c] + p[3][c] + 2) / 4);
                }
            }
        }
}

/* a level's blocks in rows (cols x rows blocks), from its pixels: RGBA8 as it is, BC7 a block of each 4x4 (the edge's
   pixels repeated past it) */
static void encode(const uint8_t *px, uint32_t w, uint32_t h, int bc7, int srgb, uint8_t *blocks) {
    if (!bc7) {
        memcpy(blocks, px, (size_t)w * h * 4);
        return;
    }
    bc7enc_compress_block_params p;
    memset(&p, 0, sizeof p);
    p.m_max_partitions_mode = BC7ENC_MAX_PARTITIONS1;
    p.m_try_least_squares = BC7ENC_TRUE;
    p.m_mode_partition_estimation_filterbank = BC7ENC_TRUE;
    p.m_use_mode5_for_alpha = BC7ENC_TRUE;
    p.m_use_mode7_for_alpha = BC7ENC_TRUE;
    p.m_perceptual = srgb ? BC7ENC_TRUE : BC7ENC_FALSE;   /* (bc7enc's own weights: perceptual for colour, even for data) */
    if (srgb) p.m_weights[0] = 128, p.m_weights[1] = 64, p.m_weights[2] = 16, p.m_weights[3] = 32;
    else p.m_weights[0] = p.m_weights[1] = p.m_weights[2] = p.m_weights[3] = 1;
    const uint32_t cols = (w + 3) / 4, rows = (h + 3) / 4;
    uint8_t in[64];
    for (uint32_t by = 0; by < rows; by++)
        for (uint32_t bx = 0; bx < cols; bx++) {
            for (uint32_t y = 0; y < 4; y++)
                for (uint32_t x = 0; x < 4; x++) {
                    const uint32_t sx = bx * 4 + x < w ? bx * 4 + x : w - 1, sy = by * 4 + y < h ? by * 4 + y : h - 1;
                    memcpy(in + 4 * (y * 4 + x), px + 4 * ((size_t)sy * w + sx), 4);
                }
            bc7enc_compress_block(blocks + 16 * ((size_t)by * cols + bx), in, &p);
        }
}

int bntx_from_rgba(const char *name, uint32_t format, const uint8_t comp[4], const uint8_t *rgba, uint32_t width,
                   uint32_t height, uint8_t **out, size_t *out_n, char *why, size_t why_cap) {
    const int bc7 = format == BNTX_BC7_UNORM || format == BNTX_BC7_SRGB, srgb = (format & 0xff) == 6;
    if (!bc7 && format != BNTX_RGBA8_UNORM && format != BNTX_RGBA8_SRGB) return say(why, why_cap, "format %#x is not RGBA8 or BC7", format);
    if (!rgba || !width || !height || width > BNTX_MAX_SIDE || height > BNTX_MAX_SIDE)
        return say(why, why_cap, "an image is 1 to %d pixels a side", BNTX_MAX_SIDE);
    tables();
    uint32_t levels = 1;
    while (levels < BNTX_MAX_LEVELS && (width >> levels || height >> levels)) levels++;
    const uint32_t bh = bntx_auto_block_height(format, height);
    BntxLayout L;
    if (!bntx_layout(format, width, height, levels, bh, &L)) return say(why, why_cap, "no layout for %ux%u", width, height);
    uint8_t *tiled = (uint8_t *)malloc((size_t)L.total), *a = (uint8_t *)malloc((size_t)width * height * 4),
            *c = (uint8_t *)malloc((size_t)width * height * 4),
            *blocks = (uint8_t *)malloc((size_t)((width + 3) / 4) * ((height + 3) / 4) * 16 + (size_t)width * height * 4);
    int ok = tiled && a && c && blocks;
    if (!ok) say(why, why_cap, "out of memory");
    if (ok) memcpy(a, rgba, (size_t)width * height * 4);
    for (uint32_t l = 0; ok && l < levels; l++) {
        const uint32_t w = side(width, l), h = side(height, l);
        if (l) {
            halve(a, side(width, l - 1), side(height, l - 1), c, srgb);
            uint8_t *s = a;
            a = c, c = s;
        }
        encode(a, w, h, bc7, srgb, blocks);
        bntx_swizzle(blocks, bc7 ? (w + 3) / 4 : w, bc7 ? (h + 3) / 4 : h, bc7 ? 16 : 4, L.bh[l], tiled + L.offset[l], L.size[l]);
    }
    if (ok) ok = bntx_write_tiled(name, format, width, height, levels, bh, comp, tiled, L.total, out, out_n, why, why_cap);
    free(tiled), free(a), free(c), free(blocks);
    return ok;
}

int bntx_info(const uint8_t *b, size_t n, BntxInfo *o) {
    if (!b || !o || n < 0x48 || memcmp(b, "BNTX", 4) || r32(b + 0x24) < 1) return 0;
    memset(o, 0, sizeof *o);
    const uint64_t info = r64(b + 0x28);
    if (info > n - 8) return 0;
    const uint64_t p = r64(b + info);
    if (p > n || n - p < 0xa0 || memcmp(b + p, "BRTI", 4)) return 0;
    const uint64_t no = r64(b + p + 0x60), mips = r64(b + p + 0x70);
    if (no > n - 2 || r16(b + no) > BNTX_NAME_MAX || r16(b + no) > n - no - 2 || mips > n - 8) return 0;
    memcpy(o->name, b + no + 2, r16(b + no));
    o->levels = r16(b + p + 0x16), o->format = r32(b + p + 0x1c), o->width = r32(b + p + 0x24), o->height = r32(b + p + 0x28);
    o->depth = r32(b + p + 0x2c), o->layers = r32(b + p + 0x30), o->bh_log2 = r32(b + p + 0x34), o->view = b[p + 0x5c];
    memcpy(o->comp, b + p + 0x58, 4);
    o->data = r64(b + mips), o->size = r32(b + p + 0x50);
    return o->data <= n && o->size <= n - o->data;
}
