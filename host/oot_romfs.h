/* (longshot) The game's files for the host's own readers (the boss heart containers, the map's placements): a whole file from
   the mods' index or the RomFS folder, and a zstd frame made with one of the dictionaries of Pack/ZsDic.pack.zs */
#pragma once
#include <stddef.h>
#include <stdint.h>

struct ZSTD_DDict_s;   /* (zstd.h's ZSTD_DDict) */

/* A whole file (a UTF-8 host path), malloc'd, NULL when it is not there or is empty or over 1 GB */
uint8_t *romfs_read_path(const char *path, size_t *n);
/* The RomFS file rel ("Banc/X/Y.byml.zs", no leading slash): a mod's file when a mod has it, else the RomFS folder's */
uint8_t *romfs_read(const char *rel, size_t *n);
/* 1 when the RomFS file rel is there (a mod's or the RomFS folder's) */
int romfs_exists(const char *rel);
/* A whole zstd frame (its size in its header, at most 1 GB) decoded with ddict (NULL: none), malloc'd; NULL when it is not
   one or does not decode to that size */
uint8_t *romfs_unzstd(const uint8_t *src, size_t n, const struct ZSTD_DDict_s *ddict, size_t *out_n);
/* The dictionary named name in Pack/ZsDic.pack.zs ("bcett.byml.zsdic"), to free with ZSTD_freeDDict; NULL when not found */
struct ZSTD_DDict_s *romfs_dict(const char *name);
