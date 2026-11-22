/* (longshot) A one-texture BNTX file of the Switch 2's (host/bntx_write.c): the container the game reads its textures from
   (Tex/<name>.bntx.zs, a zstd frame of it), written on the player's PC from a mod's own image (content.actor's "skin",
   content.model's PNG textures: assets/modding/docs/assets.md). Plain C, no game state and no globals but the BC7 encoder's tables.

   The layout is the game's own files', read on this PC (docs/dev/reference/assets.md): header version 4.1.1, platform
   "Ounc", one BRTI, its data in a BRTD at 0x1000, the relocation table after it; the texture block-linear in the Switch 2's
   GOB (the Tegra X1's with the offset bits 5 and 6 swapped: nx2/prompt_assets.py gob_offset, gpu/vk/vk_texture.cpp), each
   level in whole blocks of GOBs, the block height of a level the first one's lowered to the level's rows (NVN's rule,
   host/nvn_layout.c). Formats written: R8G8B8A8 and BC7, each unorm or sRGB; the image is the mod's, never the game's. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* nn::gfx's image formats as a BRTI holds them: channels << 8 | type (1 unorm, 6 sRGB) */
enum {
    BNTX_RGBA8_UNORM = 0x0b01,
    BNTX_RGBA8_SRGB = 0x0b06,
    BNTX_BC7_UNORM = 0x2001,
    BNTX_BC7_SRGB = 0x2006,
};
enum { BNTX_MAX_LEVELS = 15, BNTX_MAX_SIDE = 8192, BNTX_NAME_MAX = 127 };

/* a format's block: its pixels across and down and its bytes (1x1 for plain formats); 0 when not one this knows (the
   plain 8-bit ones, BC1 to BC7 and ASTC 4x4 to 12x12, as gpu/vk/texture_decode.cpp takes them) */
int bntx_format_block(uint32_t format, uint32_t *bw, uint32_t *bh, uint32_t *bytes);

/* The block-linear layout of a 2D texture: each level's offset from the first's and its block height (log2 of GOBs), the
   whole size. bh_log2: the first level's block height (0 to 5) */
typedef struct {
    uint32_t levels;
    uint64_t offset[BNTX_MAX_LEVELS], size[BNTX_MAX_LEVELS];
    uint32_t bh[BNTX_MAX_LEVELS];
    uint64_t total;
} BntxLayout;
int bntx_layout(uint32_t format, uint32_t width, uint32_t height, uint32_t levels, uint32_t bh_log2, BntxLayout *out);
/* the first level's block height NVN picks for a texture of that height (its rows of blocks x 1.5, in GOBs: 1 to 16) */
uint32_t bntx_auto_block_height(uint32_t format, uint32_t height);
/* one level's blocks, rows top first (cols x rows blocks of bytes each), into its block-linear form (out: the level's
   size, zeroed first) */
void bntx_swizzle(const uint8_t *linear, uint32_t cols, uint32_t rows, uint32_t bytes, uint32_t bh_log2, uint8_t *out,
                  uint64_t out_size);

/* A BNTX file of one 2D texture whose levels are already block-linear (data: layout's total bytes). comp: its channels'
   sources as the BRTI keeps them (2 red, 3 green, 4 blue, 5 alpha, 0 zero, 1 one; {2, 3, 4, 5} as they are). 1 with the
   file (malloc'd), 0 with why */
int bntx_write_tiled(const char *name, uint32_t format, uint32_t width, uint32_t height, uint32_t levels, uint32_t bh_log2,
                     const uint8_t comp[4], const uint8_t *data, uint64_t data_n, uint8_t **out, size_t *out_n, char *why,
                     size_t why_cap);

/* A BNTX file of an RGBA8 image (rows top first): its mip chain (each level the one above it halved, a 2x2 box: sRGB
   formats averaged in linear light, alpha as it is) down to 1x1, each level encoded in format (RGBA8 or BC7, unorm or
   sRGB) and laid out with NVN's block height. 1 with the file, 0 with why */
int bntx_from_rgba(const char *name, uint32_t format, const uint8_t comp[4], const uint8_t *rgba, uint32_t width,
                   uint32_t height, uint8_t **out, size_t *out_n, char *why, size_t why_cap);

/* The first texture of a BNTX file (a game's, to make a new one like it): its name (into name, NUL-ended), format, size,
   levels, block height and channels. 1, or 0 when b is no BNTX this reads */
typedef struct {
    char name[BNTX_NAME_MAX + 1];
    uint32_t format, width, height, levels, bh_log2, depth, layers, view;
    uint8_t comp[4];
    uint64_t data, size;   /* (its first level's bytes, from the file's start, and all levels') */
} BntxInfo;
int bntx_info(const uint8_t *b, size_t n, BntxInfo *out);

#ifdef __cplusplus
}
#endif
