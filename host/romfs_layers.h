/* (longshot) The RomFS as layers (host/romfs_layers.c; Modding API spec sections 4 and 6.1): the one view of the game's data
   every open of rom:/ goes through (host/nn_fs.c host_path).

   Layer 0 is the game's own RomFS, the folder extracted from the player's dump (hos_romfs_dir). It is never indexed: a path
   no layer above has is the game's file. Each mod that is on is a layer above it, in the list's order (host/mods.c index_romfs
   adds each file and folder of its romfs folder, with its mod's number as the layer). A path several layers have is served
   the last layer's copy whole: "last layer wins", the mod lowest in the list. Every layer's copy of a path is kept, in the
   layers' order, for the steps that make one file of several (host/mods.c merge_archives).

   A file made in modcache/ is served in the copies' place (romfs_made): an archive of several mods' copies. A path can also
   be served a host file whatever the layers have (romfs_serve): the resource size table.

   Everything here is built at the start (hos_mods_init), before the game's first open, and only read afterwards. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int layer;          /* the mod's number in the list (host/mods.c mods[]) */
    char *host;         /* its file or folder on this PC */
    uint64_t size;      /* bytes, as the folder's listing gave them */
    uint64_t mtime;     /* last written, in 100 ns ticks (the listing's; 0 not known) */
} RomfsCopy;

typedef struct {
    char *key;          /* the RomFS path in lower case, '/' between its parts */
    char *rel;          /* the path as the last layer spells it */
    int is_dir;
    RomfsCopy *copies;  /* each layer's copy, in the layers' order: the last is served. None for a game file made over */
    int ncopies, cap;
    char *made;         /* a file made in modcache/ served in the copies' place, or NULL */
    int logged;         /* (its first open is logged) */
} RomfsPath;

/* the copy served (the last layer's), NULL for a path no layer has */
static inline const RomfsCopy *romfs_top(const RomfsPath *p) { return p->ncopies ? &p->copies[p->ncopies - 1] : NULL; }

/* key: a RomFS path ("UI/x.zs", no mount, no leading slash) in lower case with '/', into out */
void romfs_key(const char *rel, char *out, size_t cap);

/* Layer `layer`'s copy of a path (key from romfs_key). Returns the layer whose file this one takes the place of (a lower
   layer's file of the same path, kept under it), else -1. A layer's second copy of a path (two spellings in another case on
   a case-sensitive file system) replaces its first; a folder and a file of one path: the last layer's alone */
int romfs_add(const char *key, const char *host, const char *rel, uint64_t size, uint64_t mtime, int is_dir, int layer);
/* The path of key, NULL when no layer has it and nothing is made for it */
RomfsPath *romfs_find(const char *key);
/* The path of key, added with no copy when there is none: a game file a made file is served for (NULL out of memory) */
RomfsPath *romfs_path(const char *key, const char *rel);
/* every path: for (i = 0; i < romfs_slots(); i++) if ((p = romfs_slot(i))) ... */
size_t romfs_slots(void);
RomfsPath *romfs_slot(size_t i);
size_t romfs_count(void);
/* p served from the host file `host` (a file made in modcache/) instead of its copies */
void romfs_made(RomfsPath *p, const char *host);
/* layers a and b change places (the Mods tab's move, after the start: the copies keep their mods' numbers) */
void romfs_swap(int a, int b);
/* key served from host whatever the layers have. whole: as it is; else the button prompts may merge theirs into it
   (host/prompts.c hos_prompts_romfs: the size table) */
void romfs_serve(const char *key, const char *host, int whole);

/* nn_fs.c: the host file for a RomFS path ("UI/x.zs", no mount, no leading slash), 1 with it in out; 0: the game's own */
int hos_romfs_resolve(const char *rel, char *out, size_t cap);
/* prompts.c: the layers' file for this exact RomFS path, before the prompts' replacements; the size table only when the
   prompts may merge theirs into it */
int hos_romfs_file(const char *rel, char *out, size_t cap);
/* nn_fs.c, listing a RomFS folder: fn(arg, name, is_dir, size) for each entry directly in it that the layers have and the
   game's own folder (base_dir, a host path; may not exist) does not. Returns how many */
int hos_romfs_dir_extras(const char *rel, const char *base_dir, void (*fn)(void *, const char *, int, uint64_t), void *arg);
