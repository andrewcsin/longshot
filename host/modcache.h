/* (longshot) The game folder's modcache/: what Longshot makes on this PC from the player's dump and the mods that are on
   (host/modcache.c). Made from game files, so it stays on this PC: nothing in it is shipped or uploaded.

   - hashes.txt: the content hash of each file a start read whole, with the file's size and last write. A file whose size
     and last write are those the record gives is not read again: a start with the same mods hashes nothing.
   Nothing is read or written until a step asks: with no mods there is no modcache/ (spec 16, gate 5). */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* the folder, with its trailing separator ("<game folder>/modcache/"); nothing is made yet */
void modcache_open(const char *dir);

/* a 64-bit hash of bytes, h the hash so far (MODCACHE_HASH0 to start): FNV-1a over 8 bytes at a time, not a cryptographic
   hash. Only this PC's own cache compares it, with files it could read anyway */
#define MODCACHE_HASH0 0xcbf29ce484222325ull
uint64_t modcache_mix(uint64_t h, const void *data, size_t n);
static inline uint64_t modcache_mix64(uint64_t h, uint64_t v) { return modcache_mix(h, &v, sizeof v); }

/* The content hash of the file at host (size and mtime as a folder's listing gave them; mtime 0: not known, so read): the
   record's when it has the file at that size and last write, else the file read whole. 1 with it in *hash, 0 when the file
   cannot be read */
int modcache_hash(const char *host, uint64_t size, uint64_t mtime, uint64_t *hash);
/* the same for a file whose size and last write are looked up here; *size gets its size */
int modcache_hash_path(const char *host, uint64_t *hash, uint64_t *size);
/* the size and last write of the file at host: 1 with them */
int modcache_stamp(const char *host, uint64_t *size, uint64_t *mtime);
/* the record of hashes written back when this start hashed a file (hashes.txt, through hashes.txt.new) */
void modcache_save(void);
