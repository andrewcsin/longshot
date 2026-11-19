/* (longshot) A BYML reader with bounds: the game's parameter files and placement lists (docs/map-data.md, "BYML"). Version 7,
   either byte order. Every read is checked against the file's size: a short, cut or lying file gives "not there" (0), never
   a read past its end, and no loop runs longer than the file has bytes for. host/oot_banc.c reads the map's placements with
   it. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const uint8_t *d;
    size_t n;
    int be;
    size_t keys, strs;   /* (the key and string tables) */
    uint32_t root;       /* (the root's value word, with the root's type in the node) */
    uint8_t root_type;
} Byml;

/* A value: its type byte and its word (an offset for the containers, the 64-bit and the binary values) */
typedef struct {
    uint8_t type;
    uint32_t word;
} BymlNode;

#define BYML_STRING 0xa0
#define BYML_ARRAY 0xc0
#define BYML_DICT 0xc1
#define BYML_BOOL 0xd0
#define BYML_S32 0xd1
#define BYML_F32 0xd2
#define BYML_U32 0xd3
#define BYML_S64 0xd4
#define BYML_U64 0xd5

/* d (n bytes) as a BYML (`YB` or `BY`, version 7, whose key and string tables are where the header says). 1 yes */
int byml_open(Byml *b, const uint8_t *d, size_t n);
BymlNode byml_root(const Byml *b);
/* The number of entries of an array or a dictionary node; 0 for anything else (or one cut short) */
size_t byml_count(const Byml *b, BymlNode node);
/* The value of key in a dictionary node: 1 and *out, 0 when there is none */
int byml_get(const Byml *b, BymlNode dict, const char *key, BymlNode *out);
/* Element i of an array node */
int byml_at(const Byml *b, BymlNode arr, size_t i, BymlNode *out);
/* A string node's text, which ends inside the file: a pointer into it and its length (not copied); NULL if it is not one */
const char *byml_string(const Byml *b, BymlNode node, size_t *len);
/* An integer node as an unsigned 64-bit value: u32, a non-negative s32, u64 or a non-negative s64 */
int byml_u64(const Byml *b, BymlNode node, uint64_t *out);
/* A number node as a float: f32, or an s32 or u32 (the files write a whole number that way) */
int byml_float(const Byml *b, BymlNode node, float *out);
/* An array node of exactly three numbers */
int byml_vec3(const Byml *b, BymlNode node, float out[3]);
