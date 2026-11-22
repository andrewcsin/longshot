/* (longshot) Texture packs (host/texture_packs.c): the textures the mods that are on replace, given to the renderer by
   MkwVkHost's texture_replacement (gpu/vk/vk_api.h, version 45). A pack's author reads assets/modding/docs/textures.md; the renderer's
   side is docs/dev/reference/architecture.md#texture-packs-replace-at-upload. tests/test_texture_packs_host.py */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct MkwVkTextureReplacement;

/* The largest side a pack's image may have, and the largest PNG file read */
#define TEXTURE_PACK_MAX_SIDE 8192u
#define TEXTURE_PACK_MAX_FILE (64u << 20)

/* host/mods.c, once the mods' files are indexed: ids are the manifest mods that load, in the Mods tab's order (a later one
   wins a texture two replace). game_dir and cache_dir end with their separator. Each that lists "gfx.textures" and has a
   textures/ folder is a pack; with none of them this reads nothing (not even the index) and replaces nothing */
void hos_texture_packs_start(const char *game_dir, const char *cache_dir, const char *const *ids, int n);

/* The upscale thread (an upscale recipe's job: the game's own pictures of its textures, then its job.json, off the game's
   start): 1 once it ended or when none was started, 0 after ms (for tests/test_texture_packs_host.py; the game does not wait) */
int hos_texture_packs_upscale_wait(unsigned ms);

/* MkwVkHost's (version 45): replacement i (0 past the end), its image decoded (any thread), and the pixels given back */
int hos_texture_replacement(int i, struct MkwVkTextureReplacement *out);
void *hos_texture_replacement_image(int i, uint32_t max_side, uint32_t *w, uint32_t *h);
void hos_texture_replacement_free(void *pixels);

/* (the rules, for tests/test_texture_packs_host.py) gpu/vk/texture_pack.h's full_hash and sample_signature over n bytes */
uint64_t texture_pack_full_hash(const uint8_t *p, uint64_t n);
uint64_t texture_pack_signature(const uint8_t *p, uint64_t n);
/* A BNTX's texture `name`: its data's offset and size in the file, and 1 when it is one 2D layer; 0 when it has none */
int texture_pack_bntx_find(const uint8_t *b, size_t n, const char *name, uint64_t *offset, uint64_t *size, int *plain_2d);

#ifdef __cplusplus
}
#endif
