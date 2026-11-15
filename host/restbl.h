/* The game's resource size table (host/restbl.c): System/Resource/ResourceSizeTable.Product.111.Nin_Ounce_NVN2.rsizetable.zs,
   a zstd-compressed RESTBL. The game sizes the buffer it loads a file into from the file's entry, so a mod file larger than
   the game's own needs a larger entry, and a file a mod adds needs one of its own. host/mods.c merges the tables the mods
   ship and raises the entries of the files they serve.

   From valentderah/totk-pc-recomp runtime/restbl.h (MIT):
   Copyright (c) 2026 Valiantsin Dzerakh
   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
   persons to whom the Software is furnished to do so, subject to the following conditions:
   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
   Software.
   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
   (hookshot) The estimates are Ocarina of Time's (restbl.c). The members of packs: restbl_pack_raise, after the same
   project's runtime/restbl.c (restbl_sarc_each, restbl_pack_raise). */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct Restbl Restbl;

/* The table of a decompressed RESTBL (copied); NULL when it is not one */
Restbl *restbl_parse(const uint8_t *data, size_t n);
void restbl_free(Restbl *t);
/* The table's key of a RomFS path: the path without a trailing .zs or .mc, into buf */
const char *restbl_key(const char *path, char *buf, size_t n);
/* 1 with *size when key has an entry */
int restbl_get(const Restbl *t, const char *key, uint32_t *size);
/* The entry of key raised to size (added when missing); 1 when the table changed */
int restbl_raise(Restbl *t, const char *key, uint32_t size);
/* Every entry of shipped larger than base's (or missing from base) raised in t; the number of entries raised */
int restbl_merge(Restbl *t, const Restbl *base, const Restbl *shipped);
/* The table as a decompressed RESTBL (malloc'd); NULL when out of memory */
uint8_t *restbl_write(const Restbl *t, size_t *n);
/* The number of entries (hashed and named) */
size_t restbl_count(const Restbl *t);

/* The entry a file of the key's type and decompressed size needs when the game has none for it; 0 for a type the
   table never lists (streamed sound) */
uint32_t restbl_estimate(const char *key, uint64_t size);
/* The entry of a file the game lists with `entry` for its own copy of `old` bytes (decompressed), now `new_size`: raised
   in proportion, never lowered; a BYML file (.bgyml, .byml) at least 8 bytes for each byte it grew, plus 4 KiB (restbl.c) */
uint32_t restbl_grow(const char *key, uint32_t entry, uint64_t old, uint64_t new_size);

/* The members of the SARC archive p[0..n): each(name, data, size, ctx) for every named member, in the archive's order. 0 when
   p is not a SARC archive or a member lies outside it */
typedef void RestblMember(const char *name, const uint8_t *data, size_t size, void *ctx);
int restbl_sarc_each(const uint8_t *p, size_t n, RestblMember *each, void *ctx);

/* A pack (Pack/.../x.pack.zs, decompressed: a SARC archive) whose members the game loads as resources of their own, each in
   a heap sized by its own entry. The entries of a mod's pack `mod` raised in t against the game's table `base` and the
   game's copy of the pack `orig` (NULL for a pack the game lacks): a member that grew by restbl_grow, a member the game's
   copy lacks by restbl_estimate, the others left as they are. note(key, entry before, entry after, ctx) for each raised
   entry. The number raised; -1 when either pack is not a SARC archive */
typedef void RestblNote(const char *key, uint32_t was, uint32_t now, void *ctx);
int restbl_pack_raise(Restbl *t, const Restbl *base, const uint8_t *mod, size_t mod_n, const uint8_t *orig, size_t orig_n,
                      RestblNote *note, void *ctx);
