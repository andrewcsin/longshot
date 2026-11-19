/* (longshot) The byte-level parts of the map-lights feed (host/map_lights.h), none of which reads a file or the game: the two hashes the
   game's files use, a SARC archive read and written (the palette pack), a zstd frame of raw blocks (what the game accepts without a
   dictionary: host/prompts.c's), and the resource size table with entries raised or added. Tests: tests/test_map_lights_files.py. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* MurmurHash3 (x86, 32 bit, seed 0): the game's hash of an enumeration's name ("Spot"), of a setting file's reference string, ... */
uint32_t ml_murmur3(const void *data, size_t n);
/* CRC-32 (zlib's): the resource size table's key of a RomFS path without its `.zs` */
uint32_t ml_crc32(const void *data, size_t n);

/* ---- SARC: files by name, in the order of their name hashes (multiplier 0x65), each starting on its own alignment */
typedef struct {
    char *name;            /* malloc'd */
    const uint8_t *data;   /* in the archive read (sarc_read), else the caller's */
    size_t n;
    uint32_t align;        /* a power of two: read: the largest (up to 8192) that divides the file's place; write: the one wanted (at least 4) */
} MlSarcFile;

/* The files of a little-endian archive of n bytes. 1 and *files (malloc'd, with each name malloc'd: ml_sarc_free), *count; 0 when it is
   not one or a table lies outside it */
int ml_sarc_read(const uint8_t *d, size_t n, MlSarcFile **files, size_t *count);
void ml_sarc_free(MlSarcFile *files, size_t count);
/* The archive's bytes (malloc'd, *n); the files in any order (they are sorted by hash here); NULL for none, a duplicate name or no memory */
uint8_t *ml_sarc_write(const MlSarcFile *files, size_t count, size_t *n);

/* ---- zstd: a frame of raw blocks of at most 128 KB, stating its content size. Malloc'd, *n; NULL when out of memory or too large (4 GB) */
uint8_t *ml_zstd_raw(const uint8_t *data, size_t n, size_t *out_n);

/* ---- the resource size table (decompressed: "RESTBL", version, name field size, hashed count, named count; the hashed entries (CRC-32,
   size) by CRC, then the named ones (the path in the name field, size) by path) */
typedef struct {
    const char *path;   /* the RomFS path without ".zs": "System/GameGraphics/X.bgyml" */
    uint32_t size;
} MlSizeEntry;

/* The table with each entry of want raised to at least its size, or added (by the path's CRC-32; one a named entry has is raised there).
   An entry the table has larger stays. *raised and *added count the entries changed and new. 1 with *out (malloc'd, *out_n); 0 when t is not
   a table or is out of order (nothing made) */
int ml_restbl_edit(const uint8_t *t, size_t n, const MlSizeEntry *want, size_t nwant, uint8_t **out, size_t *out_n, unsigned *raised, unsigned *added);
/* The size an entry has in t (0: none) */
uint32_t ml_restbl_get(const uint8_t *t, size_t n, const char *path);
