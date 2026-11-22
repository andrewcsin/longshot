/* (longshot) A mod's textures and models made into the game's files on the player's PC (host/mod_assets.c):
   content.actor's "skin" (PNG images in place of the textures of the copied actor's model) and the checks of a model a
   mod brings (content.model). Plain C, no game state, no
   globals; the game's files it reads are given by the caller (host/romfs_merge.c reads them through the RomFS layers) and
   what it makes is handed back, so the caller keeps it in modcache/: made from the player's game, it never leaves the PC.
   Author's guide: assets/modding/docs/assets.md; what is known of the formats: docs/dev/reference/assets.md.

   A skin. The copied actor's model is Model/<ModelProjectName>.<FmdbName>.bfres.zs (its ModelInfo component's names). The
   skinned actor's model is a copy of it, Model/<project>.<FmdbName>.bfres.zs with project its own (<word>_<id>: its
   ModelInfo's ModelProjectName and its ActorInfo row's set to it by the content stage, FmdbName kept, so the model inside
   keeps its name), whose materials name, for each texture the skin gives, <project>_<n> (n the skin's order) in place of
   the game's texture; Tex/<project>_<n>.bntx.zs is the mod's PNG made a BNTX (host/bntx_write.h). Its format: the
   texture's own (Tex/<texture>.bntx.zs of the game) colour space and channels, encoded BC7 ("auto", "bc7") or left RGBA8
   ("rgba8"); a texture the game has no file of is taken as sRGB colour. Every other texture and byte of the model is the
   game's. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#include "mod_content.h"   /* (ModContentSkin: a pack spec's skin) */

enum { MOD_ASSETS_SIDE = 4096 };

/* a file by its path: "Tex/<name>.bntx" (the game's texture, decompressed, as the layers serve it), "skins/..." (the mod's
   image, from the content stage's folder); malloc'd, NULL none */
typedef uint8_t *ModAssetsRead(const char *rel, size_t *n, void *ctx);
/* a made file: "Model/<project>.<fmdb>.bfres", "Tex/<name>.bntx" (decompressed: the caller writes it .zs). 0 stops */
typedef int ModAssetsPut(const char *rel, const uint8_t *data, size_t n, void *ctx);

/* The skin's files (above), from the copied actor's model (decompressed) and its FmdbName: 1, or 0 with why */
int mod_assets_skin(const uint8_t *model, size_t model_n, const char *project, const char *fmdb, const ModContentSkin *s,
                    int count, ModAssetsRead *read, void *rctx, ModAssetsPut *put, void *pctx, char *why, size_t why_cap);

/* The bones an actor's components name (every string under a key with "Bone" in it, FmdbNameForRepresentativeBone and
   paths aside, in every BYML member of its pack, decompressed): each once, each(name, ctx) (nonzero stops); how many */
int mod_assets_bones_named(const uint8_t *pack, size_t n, int (*each)(const char *bone, void *ctx), void *ctx);

/* A model a mod brings (its file, decompressed), for an actor whose new pack is given: a BFRES 10 of one model named fmdb
   (the file's <fmdb>, the ModelInfo's FmdbName), each texture its materials name one the mod gives or the game has
   (has_texture(name, ctx)). 1 when it can be used, with the bones the actor's components name that its skeleton lacks
   in missing (", "-joined, cut to missing_cap; "" none: those components then find no bone), or 0 with why */
int mod_assets_model_check(const uint8_t *bfres, size_t n, const char *fmdb, int (*has_texture)(const char *name, void *ctx),
                           void *ctx, const uint8_t *pack, size_t pack_n, char *missing, size_t missing_cap, char *why,
                           size_t why_cap);

/* An animation file a mod brings (Model/<name>.anim.bfres: a BFRES 10 of skeletal animations, FSKA, and no model: the
   layout docs/dev/reference/assets.md gives), against the skeleton of the actor's model (model: its file, decompressed;
   NULL not known). 1 with how many animations (*anims) and their first names (", "-joined into names); the bones it
   animates that the skeleton lacks in missing (""); or 0 with why: not such a file, a field past its end */
int mod_assets_anim_check(const uint8_t *anim, size_t n, const uint8_t *model, size_t model_n, int *anims, char *names,
                          size_t names_cap, char *missing, size_t missing_cap, char *why, size_t why_cap);

#ifdef __cplusplus
}
#endif
