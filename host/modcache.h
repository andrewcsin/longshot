/* (longshot) The game folder's modcache/: what Longshot makes on this PC from the player's dump and the mods that are on
   (host/modcache.c). Made from game files, so it stays on this PC: nothing in it is shipped or uploaded.

   - hashes.txt: the content hash of each file a start read whole, with the file's size and last write. A file whose size
     and last write are those the record gives is not read again: a start with the same mods hashes nothing.
   - files/: the files made from the layers (host/romfs_merge.c: packs with members a mod puts in by their path, files its
     typed patches change), each named by the key of what it is made of (its inputs' content hashes and order) and its
     name, with a record beside it (<file>.txt: the key, the file's size and content hash). A file whose record does not fit
     it is made again. Kept under MODCACHE_FILES_MAX: at the end of a start the files it did not use go, oldest first,
     until the folder is under it (modcache_trim); a file this start serves is never removed.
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
/* path of a file of the cache's own (name: "members.txt"), into path: 0 when no folder is open or it does not fit; make: the
   folder made first */
int modcache_path(const char *name, char *path, size_t cap, int make);
/* the record of hashes written back when this start hashed a file (hashes.txt, through hashes.txt.new) */
void modcache_save(void);

/* ---- made files */
#define MODCACHE_FILES_MAX (1ull << 30)   /* (files/ at most, beyond what this start uses: about 1 GiB) */
/* 1 with path (files/<key>-<name>) when the file made for key is there whole, as its record gives it, with the note the
   record keeps (what the step that made it needs to say again: NULL none); it counts as used */
#define MODCACHE_NOTE 512
int modcache_made(uint64_t key, const char *name, char *path, size_t cap, char *note, size_t note_cap);
/* data written as the file made for key (a zstd frame of raw blocks when name ends in .zs, as the game reads one: host/zs.c
   hos_zs_write), then its record with note (one line of text, cut to MODCACHE_NOTE bytes; NULL none); 1 with its path, which
   counts as used */
int modcache_put(uint64_t key, const char *name, const uint8_t *data, size_t n, const char *note, char *path, size_t cap);
/* the files of files/ this start did not use (modcache_made, modcache_put) removed, oldest first, while the folder holds
   more than cap bytes; half-written ones and records without their file always */
void modcache_trim(uint64_t cap);
