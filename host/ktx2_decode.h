/* (longshot) A texture pack's KTX2 image (host/ktx2_decode.c), as host/png_decode.h's PNG: read from the pack's own file into
   RGBA8 for the renderer, which makes its own mip chain (assets/modding/docs/textures.md). Taken: the 8-bit uncompressed formats
   (R8, R8G8, R8G8B8, B8G8R8, R8G8B8A8, B8G8R8A8, UNORM or sRGB: the renderer follows the game's texture's colour space either
   way), no supercompression, one 2D image (one layer, one face); its first level is read, the others are left. Not taken:
   Basis Universal, BC and the other block formats, Zstandard or ZLIB supercompression, 16-bit and float formats: each
   refused with its reason. tests/test_texture_packs_host.py */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The image's first level as RGBA8, *w x *h (malloc'd), no side over max_side; NULL with why */
uint8_t *ktx2_decode_rgba(const uint8_t *data, size_t n, uint32_t max_side, uint32_t *w, uint32_t *h, char *why, size_t cap);

#ifdef __cplusplus
}
#endif
