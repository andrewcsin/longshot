/* (longshot) PNG images for texture packs (host/png_decode.c): a mod's own image, decoded by the host to RGBA8, never by the game.
   The file is untrusted input; every size is checked before it is used. tests/test_png_decode.py */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The largest side png_decode_rgba takes at all (a caller's max_side above it is lowered to it) */
#define PNG_DECODE_MAX_SIDE 16384u
/* ...and at 16 bits a channel, whose inflated rows are twice an 8-bit image's (the decode's peak: the inflated rows and the
   RGBA8 result, about 8 x the pixels for an 8-bit RGBA image, 12 x at 16 bits) */
#define PNG_DECODE_MAX_SIDE_16 4096u

/* The PNG in data[0, n) as RGBA8 rows, top first: malloc'd, *w x *h x 4 bytes. Takes every PNG of the standard's colour
   types and bit depths (grey, grey and alpha, RGB, RGBA, a palette; 1 to 16 bits, 16 kept as their high byte; tRNS),
   not interlaced. NULL, with the reason in why (cap bytes), for anything else: not a PNG, a chunk past the end or with a
   wrong CRC, an unknown critical chunk, no IEND, a side of 0 or over max_side, an interlaced image, image data that inflates
   to more or less than the image needs, an unknown row filter, a palette index past the palette */
uint8_t *png_decode_rgba(const uint8_t *data, size_t n, uint32_t max_side, uint32_t *w, uint32_t *h, char *why, size_t cap);

#ifdef __cplusplus
}
#endif
