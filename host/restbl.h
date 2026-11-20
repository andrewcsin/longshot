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
   project's runtime/restbl.c (restbl_sarc_each, restbl_pack_raise). (longshot) restbl_sarc_merge is Longshot's own. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct Restbl Restbl;

/* The version of the rules below that size a file (restbl_estimate, restbl_grow, restbl_pack_raise and the type factors):
   a size table made from the final files is kept by it (host/mods.c fit_sizes), so another rule makes the table again.
   Bumped with any change to them: tests/test_mods_packs.py holds the rules' text's hash for each number */
#define RESTBL_RULES 1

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

/* (longshot) One archive out of several mods' copies of it (host/mods.c merge_archives; not from totk-pc-recomp). Each copy
   is the game's archive `base` with some members changed, added or left out; all of them decompressed SARC archives. The
   merged archive has each member from the copy that changed it:
   - a member is a name; an archive that holds a name several times (the layout archives hold each layout four times) has
     them taken together, in their order;
   - a copy changed a member when its bytes differ from the game's, or the game has none of that name (added);
   - copies are in the mods' order, the last one the lowest in the list: where several changed one member the last of
     them wins it. Every copy whose change of that member is not the bytes the archive gets has it counted in its `lost`,
     and clash(member, that copy, the copy that won, ctx) says so. Two copies with the same bytes for a member do not
     clash;
   - a member the game has and the LAST copy leaves out is left out (as that copy alone would be served), `dropped` counts
     them; one that only a copy above it leaves out stays;
   - each member is placed at an offset that is a multiple of the power of two its offset in its own archive was (at least
     8, at most 8 KiB), counted from the archive's start and from its data's start (the data's first member: from the
     archive's start only), so whatever alignment its archive gave it is kept; the nodes are in the order of their hashes,
     as the game's tools write them;
   - the result is never larger than `limit` bytes, nor than the game's archive and the copies together (a copy whose
     members share bytes would otherwise be written out many times over).
   `used` of a copy: the members of the merged archive that are its own changes.
   Returns RESTBL_MERGED with the archive (malloc'd) in *out, *out_n and its members' count in *members;
   RESTBL_NOTHING when no copy above the last gives a member (the last copy as it is holds everything: nothing is made);
   RESTBL_UNREADABLE when the game's (*bad = -1) or a copy's (*bad = its index) is not a SARC archive this can take (not
   little-endian, a member outside it, a member without a name, another hash key than the game's, a hash that is not its
   name's); RESTBL_TOO_LARGE when the result would be over `limit` or larger than what it is made of, cannot be a SARC
   archive (over 65,535 members or 4 GiB), or memory ran out */
enum { RESTBL_MERGED = 1, RESTBL_NOTHING = 0, RESTBL_UNREADABLE = -1, RESTBL_TOO_LARGE = -2 };
typedef struct {
    const uint8_t *p;        /* in: the copy, decompressed */
    size_t n;
    int used, lost, dropped; /* out */
} RestblCopy;
typedef void RestblClash(const char *member, int loser, int winner, void *ctx);
int restbl_sarc_merge(const uint8_t *base, size_t base_n, RestblCopy *copies, int ncopies, size_t limit, uint8_t **out,
                      size_t *out_n, int *members, int *bad, RestblClash *clash, void *ctx);

/* (longshot) Members put into an archive by their path (host/romfs_merge.c: a mod's romfs/<archive>/<member> files and the
   members its typed patches change). base is a decompressed SARC archive; each put names a member and gives its new bytes:
   a member the archive has once is replaced (keeping its hash, flags and alignment), one it lacks is added (its name hashed
   by the archive's key, aligned as the archive's largest of members with the same extension), one it holds several times is
   left as it is (which one is meant is not known), as is a new name that is not printable ASCII with '/' between its parts
   or whose hash another member's name has.
   Each put's status says which. Returns RESTBL_MERGED with the archive (malloc'd), RESTBL_NOTHING when no put changes it,
   RESTBL_UNREADABLE when base is not an archive this can take, RESTBL_TOO_LARGE when the result would be over limit or
   larger than base and the puts together (with each member's padding to its alignment, and an added member's table entry
   and name), or cannot be a SARC archive */
enum { RESTBL_PUT_NOT = 0, RESTBL_PUT_REPLACED = 1, RESTBL_PUT_ADDED = 2, RESTBL_PUT_SAME = 3 };
typedef struct {
    const char *name;        /* in: the member's path inside the archive */
    const uint8_t *data;     /* in: its bytes */
    size_t size;
    int only_replace;        /* in: a member the archive lacks is not added (status RESTBL_PUT_NOT) */
    int status;              /* out: RESTBL_PUT_* */
} RestblPut;
int restbl_sarc_put(const uint8_t *base, size_t base_n, RestblPut *puts, int nputs, size_t limit, uint8_t **out, size_t *out_n);
