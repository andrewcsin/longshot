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

   Typed patches (mod_patch.h). A mod's patches/<any path>.json, beside its romfs folder, changes keys of one BYML file:
   a file of the RomFS (what the layers serve, or the game's own), or else a member of the packs, changed in every pack that
   carries it. The patches of one file are applied in the layers' order, each mod's in its files' paths' order, onto the
   file the layers serve (or the member file a mod puts in); a mod lower in the list that serves the whole file (or the
   member, or the whole pack changing it) wins over the patches of mods above it. Two mods that set one key to different
   values are a conflict, named in the log and on the Mods tab ("both A and B set Octorok's Life: B's is used"): read from
   the ops alone, so a start that makes nothing says it too. The patched file is written with the host's own BYML writer
   and made in modcache/files/ like the packs.

   New packs (romfs_content_pack): a content stage's new actor is a copy of the pack of the actor it copies, as the layers
   serve it once every member and patch is in (so another mod's change of a member the copy carries is in it too), with the
   new actor's parameters added (host/mod_content_pack.c). Made in modcache/files/ by the content of what it is made of.

   With no member file and no patch file in any mod nothing is read: the game's packs are only looked into (once, the
   result kept in modcache/members.txt) when a member or a member's patch is to go into every pack that carries it. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* the index walk (host/mods.c index_romfs): layer `layer`'s member file `host` for the member `member` (its path inside the
   archive, '/' between parts, as the mod spells it) of the archive at archive_rel (its RomFS path; archive_key: in lower case) */
void romfs_member(const char *archive_key, const char *archive_rel, const char *member, const char *host, uint64_t size,
                  uint64_t mtime, int layer);
/* the index walk: layer `layer`'s patch file `host` (file: its path in the mod's folder, "patches/x.json", for the log) */
void romfs_patch(const char *file, const char *host, uint64_t size, uint64_t mtime, int layer);

/* (longshot) the index walk: layer `layer`'s content stage made a new actor's pack spec (spec_host: packs/<name>.txt in the
   stage's output folder dir; host/mod_content.h). The step makes Pack/Actor/<name>.pack.zs of the pack the layers serve
   for the actor it copies (after that pack's own members and patches), in modcache/files/ by content, and serves it */
void romfs_content_pack(const char *spec_host, const char *dir, int layer);

/* (longshot) The makers of a content pack's assets (host/mod_assets.h), set by the content stage (host/modapi/content.c) when
   a mod has a content module: a new actor's skin (its copied model with the skin's textures) and the check of a model a mod brings. NULL (the default, and with
   no content module): a pack spec's skin lines are said and not made. Kept as hooks so the merged-file step links without
   the encoders (the mods' checks build it alone) */
struct ModContentSkin;
typedef struct {
    int (*skin)(const uint8_t *model, size_t model_n, const char *project, const char *fmdb, const struct ModContentSkin *s,
                int count, uint8_t *(*read)(const char *rel, size_t *n, void *ctx), void *rctx,
                int (*put)(const char *rel, const uint8_t *data, size_t n, void *ctx), void *pctx, char *why, size_t why_cap);
    /* a new actor's model of the mod's (its file, decompressed), checked against the actor's new pack */
    int (*model_check)(const uint8_t *bfres, size_t n, const char *fmdb, int (*has_texture)(const char *name, void *ctx), void *ctx,
                       const uint8_t *pack, size_t pack_n, char *missing, size_t missing_cap, char *why, size_t why_cap);
    /* an animation file of the mod's (decompressed), against the actor's model (decompressed, NULL not known) */
    int (*anim_check)(const uint8_t *anim, size_t n, const uint8_t *model, size_t model_n, int *anims, char *names, size_t names_cap,
                      char *missing, size_t missing_cap, char *why, size_t why_cap);
} RomfsAssets;
void romfs_merge_assets(const RomfsAssets *makers);

/* what each layer's parts came to, for the Mods tab and the log */
typedef struct {
    int members;        /* its member files */
    int applied;        /* the packs its member files went into, counted once a pack and member */
    int packs;          /* the packs it changed */
    int taken;          /* its members a mod lower in the list put into the same pack (or serves changed whole) */
    int unused;         /* its members no pack takes: the archive is nowhere, or a new member's name cannot go into one */
    char note[200];     /* the first of those, in words */
    int patch_files;    /* its patch files (patches/<path>.json) */
    int patch_bad;      /* those that are not patch files (patch_note says why) */
    int patched;        /* those applied (some of their ops at least) */
    int patch_failed;   /* those with ops that do not apply, or whose target is in no file */
    int patch_taken;    /* those whose target a mod lower in the list serves whole */
    int patch_lost;     /* those with a key a mod lower in the list sets otherwise */
    char patch_note[200];
    char conflict[200]; /* the first conflict it is in: "Both A and B set X's Y: B's is used" */
} RomfsMergeCount;

/* The step: every archive with members to go into it made (or found made before) in modcache/files/ and served in its
   place (romfs_made). romfs_dir: the game's RomFS; cache_dir: modcache/ with its trailing separator; names[layer]: the
   layers' (mods') names for the log; is_game_file(rel, out, cap): the game's file for a RomFS path in any case, 1 with it */
void romfs_merge(const char *romfs_dir, const char *const *names, int nlayers,
                 int (*game_file)(const char *rel, char *out, size_t cap));
/* (longshot) Everything the index walk gave and the step counted forgotten, for a dev-mode rebuild that walks the mods'
   folders again (host/mods.c hos_mods_hot). The files made stay in modcache/: what is the same is found made */
void romfs_merge_reset(void);
/* layer's counts (zeros for one with nothing) */
const RomfsMergeCount *romfs_merge_count(int layer);
