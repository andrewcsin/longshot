/* (longshot) The game's RomFS read in place from the player's .nup, through the index the builder wrote into the game
   folder (longshot_romfs.idx: rust/crates/game-files/src/romfs.rs has the format). The builder no longer unpacks the
   26 GB: each file the .nup stores as it is, is read from the .nup at its offset; the few the .nup keeps as zstd frames
   were unpacked by the builder into longshot_romfs_unpacked/ beside the index, and are read from there as files.

   The index is read whole at open and never changes after: every lookup is a binary search over it, and every read a
   positional read (pread, ReadFile with an offset) on the .nup's one handle, so any number of threads read at once
   with no lock. Paths are the RomFS's, '/' or '\' between their parts (runs of them one), case as the game spells them.

   Plain C with no host dependency, so tests/romfs_index_test.c builds it alone. */
#ifndef HOS_ROMFS_INDEX_H
#define HOS_ROMFS_INDEX_H
#include <stddef.h>
#include <stdint.h>

typedef struct HosRomfsIndex HosRomfsIndex;

/* A file found: its size, and where it is (in the .nup at offset, or unpacked beside the index) */
typedef struct {
    uint64_t offset, size;
    int unpacked;
} HosRomfsEntry;

/* The index at index_path (UTF-8), its .nup opened and checked to be the one it was made from (its size and its TOC's
   SHA-256, from the .nup's header). NULL on failure, with why (stable code first: "nup_moved: ...", "romfs_index_bad: ...") */
HosRomfsIndex *hos_romfs_index_open(const char *index_path, char *why, size_t cap);
void hos_romfs_index_close(HosRomfsIndex *ix);

/* rel: 1 a file (*out filled), 2 a folder, 0 neither */
int hos_romfs_index_find(const HosRomfsIndex *ix, const char *rel, HosRomfsEntry *out);

/* up to n bytes of a file found in the .nup, from off: the bytes read (fewer past its end), -1 on a read error */
int64_t hos_romfs_index_read(const HosRomfsIndex *ix, const HosRomfsEntry *e, uint64_t off, void *buf, uint64_t n);

/* the host path of an unpacked file (beside the index); 0 when cut short */
int hos_romfs_index_unpacked_path(const HosRomfsIndex *ix, const char *rel, char *out, size_t cap);

/* the entries of folder rel ("" the root): fn(arg, name, is_dir, size) for each, files and folders, each once; the
   count, or -1 when rel is no folder */
int hos_romfs_index_list(const HosRomfsIndex *ix, const char *rel, void (*fn)(void *arg, const char *name, int is_dir, uint64_t size),
                         void *arg);

/* the .nup's path (UTF-8), the files */
const char *hos_romfs_index_nup(const HosRomfsIndex *ix);
uint32_t hos_romfs_index_count(const HosRomfsIndex *ix);
#endif
