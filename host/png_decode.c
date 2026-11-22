/* (longshot) PNG images for texture packs: png_decode.h. The chunks are read and checked here; the image data is inflated by
   miniz's tinfl (third_party/miniz, already in the executable for host/mod_archive.c), into a buffer of exactly the size the
   header says, so a stream that inflates to more stops there. No other PNG library is vendored: what a texture pack needs is
   small (one image, not interlaced), and a smaller decoder is less to trust with a file anyone can write. */
#include "png_decode.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "miniz.h"

static uint8_t *fail(char *why, size_t cap, const char *fmt, ...) {
    if (why && cap) {
        va_list a;
        va_start(a, fmt);
        vsnprintf(why, cap, fmt, a);
        va_end(a);
    }
    return NULL;
}

/* A chunk's type for a refusal's text: its four bytes, each one that is not an ASCII letter (a damaged file's) as '?', so the
   reason, which the host's log and the Mods tab show, stays plain ASCII */
static const char *chunk_name(const uint8_t *ty, char out[5]) {
    for (int i = 0; i < 4; i++)
        out[i] = (char)((ty[i] >= 'A' && ty[i] <= 'Z') || (ty[i] >= 'a' && ty[i] <= 'z') ? ty[i] : '?');
    out[4] = 0;
    return out;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static uint32_t crc_table[256];
static int crc_state;   /* (__atomic) 0 not filled, 1 being filled, 2 filled */
/* (filled once, by whichever thread comes first: the texture decoder's, the UI images' and the main thread decode PNGs;
   one that comes while another fills it waits for the whole table, never reading it half filled) */
static void crc_init(void) {
    if (__atomic_load_n(&crc_state, __ATOMIC_ACQUIRE) == 2) return;
    int expect = 0;
    if (__atomic_compare_exchange_n(&crc_state, &expect, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        __atomic_store_n(&crc_state, 2, __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&crc_state, __ATOMIC_ACQUIRE) != 2) {}
}
static uint32_t crc32_of(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static int paeth(int a, int b, int c) {
    const int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

uint8_t *png_decode_rgba(const uint8_t *data, size_t n, uint32_t max_side, uint32_t *w_out, uint32_t *h_out, char *why,
                         size_t cap) {
    static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (!data || n < 8 || memcmp(data, magic, 8)) return fail(why, cap, "not a PNG file");
    if (!max_side || max_side > PNG_DECODE_MAX_SIDE) max_side = PNG_DECODE_MAX_SIDE;
    crc_init();
    uint32_t w = 0, h = 0;
    int depth = 0, type = -1, seen_ihdr = 0, seen_iend = 0, seen_idat = 0;
    uint8_t palette[256][4];
    int npalette = 0, has_key = 0;
    uint16_t key[3] = {0, 0, 0};
    uint8_t *idat = NULL;
    size_t idat_n = 0, at = 8;
    while (at < n) {
        if (n - at < 12) {
            free(idat);
            return fail(why, cap, "a chunk runs past the end of the file");
        }
        const uint32_t len = be32(data + at);
        const uint8_t *ty = data + at + 4, *body = data + at + 8;
        if (len > 0x7FFFFFFFu || len > n - at - 12) {
            free(idat);
            return fail(why, cap, "a chunk runs past the end of the file");
        }
        if (crc32_of(ty, (size_t)len + 4) != be32(body + len)) {
            free(idat);
            char name[5];
            return fail(why, cap, "the chunk %s has a wrong CRC (the file is damaged)", chunk_name(ty, name));
        }
        at += 12 + (size_t)len;
        if (!seen_ihdr && memcmp(ty, "IHDR", 4)) {
            free(idat);
            return fail(why, cap, "the first chunk is not IHDR");
        }
        if (!memcmp(ty, "IHDR", 4)) {
            if (seen_ihdr || len != 13) {
                free(idat);
                return fail(why, cap, "a wrong IHDR chunk");
            }
            seen_ihdr = 1;
            w = be32(body), h = be32(body + 4), depth = body[8], type = body[9];
            if (body[10] || body[11]) return fail(why, cap, "an unknown compression or filter method");
            if (body[12]) return fail(why, cap, "an interlaced PNG: save it without interlacing");
            if (!w || !h) return fail(why, cap, "an image of %ux%u pixels", w, h);
            if (w > max_side || h > max_side)
                return fail(why, cap, "%ux%u pixels: at most %u on a side", w, h, max_side);
            const int ok = (type == 0 && (depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16)) ||
                           (type == 3 && (depth == 1 || depth == 2 || depth == 4 || depth == 8)) ||
                           ((type == 2 || type == 4 || type == 6) && (depth == 8 || depth == 16));
            if (!ok) return fail(why, cap, "colour type %d with %d bits is not a PNG's", type, depth);
            if (depth == 16 && (w > PNG_DECODE_MAX_SIDE_16 || h > PNG_DECODE_MAX_SIDE_16))   /* (its rows twice an 8-bit one's) */
                return fail(why, cap, "%ux%u pixels at 16 bits a channel: at most %u on a side; save it with 8 bits a channel",
                            w, h, PNG_DECODE_MAX_SIDE_16);
        } else if (!memcmp(ty, "PLTE", 4)) {
            if (seen_idat || npalette || len % 3 || !len || len / 3 > 256) {
                free(idat);
                return fail(why, cap, "a wrong PLTE chunk");
            }
            npalette = (int)(len / 3);
            for (int i = 0; i < npalette; i++)
                palette[i][0] = body[3 * i], palette[i][1] = body[3 * i + 1], palette[i][2] = body[3 * i + 2], palette[i][3] = 255;
        } else if (!memcmp(ty, "tRNS", 4)) {
            if (type == 3) {
                if (len > (uint32_t)npalette) {
                    free(idat);
                    return fail(why, cap, "a tRNS chunk longer than the palette");
                }
                for (uint32_t i = 0; i < len; i++) palette[i][3] = body[i];
            } else if (type == 0 && len == 2) {
                has_key = 1, key[0] = (uint16_t)(body[0] << 8 | body[1]);
            } else if (type == 2 && len == 6) {
                has_key = 1;
                for (int i = 0; i < 3; i++) key[i] = (uint16_t)(body[2 * i] << 8 | body[2 * i + 1]);
            }   /* (any other: ignored, as the standard's decoders do) */
        } else if (!memcmp(ty, "IDAT", 4)) {
            seen_idat = 1;
            uint8_t *more = (uint8_t *)realloc(idat, idat_n + len + 1);
            if (!more) {
                free(idat);
                return fail(why, cap, "out of memory");
            }
            idat = more;
            memcpy(idat + idat_n, body, len);
            idat_n += len;
        } else if (!memcmp(ty, "IEND", 4)) {
            seen_iend = 1;
            break;
        } else if (!(ty[0] & 0x20)) {   /* (a critical chunk this decoder does not know: the image cannot be read right) */
            free(idat);
            char name[5];
            return fail(why, cap, "an unknown critical chunk %s", chunk_name(ty, name));
        }
    }
    if (!seen_iend || !seen_idat) {
        free(idat);
        return fail(why, cap, seen_idat ? "no IEND chunk (the file is cut short)" : "no image data");
    }
    if (type == 3 && !npalette) {
        free(idat);
        return fail(why, cap, "a palette image with no palette");
    }
    const int channels = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : 4;
    const uint64_t row = ((uint64_t)w * channels * depth + 7) / 8;   /* (the filter byte comes on top) */
    const uint64_t raw_n = (row + 1) * h;
    const size_t bpp = (size_t)(channels * depth + 7) / 8;
    uint8_t *raw = (uint8_t *)malloc((size_t)raw_n + 1);
    uint8_t *out = raw ? (uint8_t *)malloc((size_t)w * h * 4) : NULL;
    if (!raw || !out) {
        free(idat), free(raw), free(out);
        return fail(why, cap, "out of memory for %ux%u pixels", w, h);
    }
    /* (exactly the image's bytes: one more is refused, as a stream that does not end where the image does) */
    const size_t got = tinfl_decompress_mem_to_mem(raw, (size_t)raw_n, idat, idat_n, TINFL_FLAG_PARSE_ZLIB_HEADER);
    free(idat);
    if (got == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED || got != raw_n) {
        free(raw), free(out);
        return fail(why, cap, got == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED ? "the image data cannot be inflated, or holds more than the image"
                                                                       : "the image data is shorter than the image");
    }
    /* the rows' filters undone in place: each row's bytes after its filter byte */
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *r = raw + (size_t)y * (row + 1);
        const uint8_t *prev = y ? raw + (size_t)(y - 1) * (row + 1) + 1 : NULL;
        const int f = r[0];
        uint8_t *x = r + 1;
        if (f > 4) {
            free(raw), free(out);
            return fail(why, cap, "row %u has an unknown filter %d", y, f);
        }
        for (size_t i = 0; i < row; i++) {
            const int a = i >= bpp ? x[i - bpp] : 0, b = prev ? prev[i] : 0, c = prev && i >= bpp ? prev[i - bpp] : 0;
            switch (f) {
            case 1: x[i] = (uint8_t)(x[i] + a); break;
            case 2: x[i] = (uint8_t)(x[i] + b); break;
            case 3: x[i] = (uint8_t)(x[i] + ((a + b) >> 1)); break;
            case 4: x[i] = (uint8_t)(x[i] + paeth(a, b, c)); break;
            default: break;
            }
        }
    }
    /* to RGBA8 */
    const int maxv = (1 << depth) - 1;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *x = raw + (size_t)y * (row + 1) + 1;
        uint8_t *o = out + (size_t)y * w * 4;
        for (uint32_t i = 0; i < w; i++, o += 4) {
            uint32_t s[4];
            for (int c = 0; c < channels; c++) {
                const uint64_t bit = ((uint64_t)i * channels + c) * depth;
                if (depth == 16) s[c] = (uint32_t)(x[bit / 8] << 8 | x[bit / 8 + 1]);
                else if (depth == 8) s[c] = x[bit / 8];
                else s[c] = (uint32_t)(x[bit / 8] >> (8 - depth - (int)(bit % 8))) & (uint32_t)maxv;
            }
            if (type == 3) {
                if ((int)s[0] >= npalette) {
                    free(raw), free(out);
                    return fail(why, cap, "a pixel's palette index %u is past the palette's %d colours", s[0], npalette);
                }
                memcpy(o, palette[s[0]], 4);
                continue;
            }
            const int keyed = has_key && (type == 0 ? s[0] == key[0] : type == 2 && s[0] == key[0] && s[1] == key[1] && s[2] == key[2]);
            uint8_t v[4];
            for (int c = 0; c < channels; c++)
                v[c] = depth == 16 ? (uint8_t)(s[c] >> 8) : depth == 8 ? (uint8_t)s[c] : (uint8_t)(s[c] * 255 / (uint32_t)maxv);
            switch (type) {
            case 0: o[0] = o[1] = o[2] = v[0], o[3] = keyed ? 0 : 255; break;
            case 2: o[0] = v[0], o[1] = v[1], o[2] = v[2], o[3] = keyed ? 0 : 255; break;
            case 4: o[0] = o[1] = o[2] = v[0], o[3] = v[1]; break;
            default: o[0] = v[0], o[1] = v[1], o[2] = v[2], o[3] = v[3]; break;
            }
        }
    }
    free(raw);
    *w_out = w, *h_out = h;
    if (why && cap) why[0] = 0;
    return out;
}
