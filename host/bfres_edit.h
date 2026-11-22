/* (longshot) The game's models (BFRES 10, Model/<project>.<fmdb>.bfres.zs), read and renamed on the player's PC
   (host/bfres_edit.c): what content.actor's "skin" and content.model's checks need (assets/modding/docs/assets.md). Plain C, no
   game state, no globals; every offset of the file is checked before it is read (a mod's model is untrusted input).

   What it knows of the format, read from the game's own files on this PC (docs/dev/reference/assets.md says which and
   how sure): the header "FRES    ", version 10.x (the game's are 10.4.0); its string pool (_STR: a count, then each
   string a u16 length, its bytes and a NUL, 2-aligned) and relocation table (_RLT: sections of pointers, each pointer a
   u64 offset from the file's start until the game relocates it); one model (FMDL: its name, skeleton, materials); a
   material (FMAT, 0xb0 bytes each) names its textures by an array of string pointers (+0x20, the count at +0xa2); a
   skeleton (FSKL) its bones (0x58 bytes each, the name first; the count at +0x38).

   A rename changes no structure: the new names are strings added to the pool (in the room the file has between its pool
   and its GPU buffers, the pool's section grown over them; or, where there is none, after everything, before the
   relocation table, which moves), and the material's pointers (and the file's own name) are set to them. Every other
   byte is the copied model's. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { BFRES_NAME_MAX = 255 };

typedef struct {
    uint32_t version;   /* (the header's: 0x000a0400 is 10.4.0) */
    int models, materials, bones, textures;   /* (textures: distinct names the materials use) */
    char model[BFRES_NAME_MAX + 1];           /* the model's (FMDL's) name */
    char file[BFRES_NAME_MAX + 1];            /* the file's own name ("<project>.<fmdb>") */
} BfresInfo;

/* 1 with the file's facts, or 0 with why: not a BFRES, a version other than 10, not one model, a field past the file */
int bfres_info(const uint8_t *b, size_t n, BfresInfo *out, char *why, size_t why_cap);
/* each distinct texture name the model's materials use, in their order (each(name, ctx); nonzero stops): how many, -1 not
   a BFRES this reads */
int bfres_each_texture(const uint8_t *b, size_t n, int (*each)(const char *name, void *ctx), void *ctx);
/* each bone of the model's skeleton, in its order: how many, -1 not a BFRES this reads */
int bfres_each_bone(const uint8_t *b, size_t n, int (*each)(const char *name, void *ctx), void *ctx);

/* A copy of the model with the textures from[i] its materials name named to[i] instead (count of them, each from[] one
   its materials use), and the file's own name file_name (NULL: kept). 1 with the copy (malloc'd), 0 with why */
int bfres_rename_textures(const uint8_t *b, size_t n, const char *const *from, const char *const *to, int count,
                          const char *file_name, uint8_t **out, size_t *out_n, char *why, size_t why_cap);

#ifdef __cplusplus
}
#endif
