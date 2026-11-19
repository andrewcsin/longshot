/* (longshot) The merged-file step (host/romfs_merge.c; Modding API spec 6.1): files made on this PC from the RomFS layers
   (host/romfs_layers.h) and the parts of files the mods ship, after the layers are indexed (and the archives several mods
   have are made one, host/mods.c merge_archives) and before the size table is made of the final files (fit_sizes).

   Pack members by their path. A mod's folder named as an archive, romfs/<archive's RomFS path>/ (a folder whose name ends
   in .zs, e.g. romfs/Pack/Actor/Enemy_X.pack.zs/), holds members by their path inside it:

     romfs/Pack/Actor/Enemy_X.pack.zs/Component/EnemyParam/X.game__component__EnemyParam.bgyml

   is that member's new bytes, put into that archive, and into every other pack of the game's (its Pack/ folder) that
   carries a member of the same path: the game loads a resource by its path once, whichever pack it comes from first, so
   every copy has to be the same. A member that archive lacks is added to it alone; another pack only has members it already
   carries replaced. Where several mods put the same member into one pack, the last layer's (the mod lowest in the list)
   is used and the others are said to be taken, in the log and on the Mods tab. A mod lower in the list that serves the
   whole pack (romfs/<archive>) and changes the member there wins over a member file of a mod above it.

   The archive the member goes into is the one the layers serve (the game's, a mod's whole copy, or the archive made of
   several mods' copies), written again with restbl_sarc_put (each member keeps the alignment its archive gave it) as a
   zstd frame of raw blocks, which the game reads without the pack dictionary. Made in modcache/files/ by the content of
   what it is made of (modcache.h), so a start with the same files reads none of them.

   With no member file in any mod nothing is read: the game's packs are only looked into (once, the result kept in
   modcache/members.txt) when a member is to go into every pack that carries it. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* the index walk (host/mods.c index_romfs): layer `layer`'s member file `host` for the member `member` (its path inside the
   archive, '/' between parts, as the mod spells it) of the archive at archive_rel (its RomFS path; archive_key: in lower case) */
void romfs_member(const char *archive_key, const char *archive_rel, const char *member, const char *host, uint64_t size,
                  uint64_t mtime, int layer);

/* what each layer's parts came to, for the Mods tab and the log */
typedef struct {
    int members;        /* its member files */
    int applied;        /* the packs its member files went into, counted once a pack and member */
    int packs;          /* the packs it changed */
    int taken;          /* its members a mod lower in the list put into the same pack (or serves changed whole) */
    int unused;         /* its members no pack takes: the archive is nowhere, or a new member's name cannot go into one */
    char note[200];     /* the first of those, in words */
} RomfsMergeCount;

/* The step: every archive with members to go into it made (or found made before) in modcache/files/ and served in its
   place (romfs_made). romfs_dir: the game's RomFS; cache_dir: modcache/ with its trailing separator; names[layer]: the
   layers' (mods') names for the log; is_game_file(rel, out, cap): the game's file for a RomFS path in any case, 1 with it */
void romfs_merge(const char *romfs_dir, const char *const *names, int nlayers,
                 int (*game_file)(const char *rel, char *out, size_t cap));
/* layer's counts (zeros for one with nothing) */
const RomfsMergeCount *romfs_merge_count(int layer);
