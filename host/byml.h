/* (longshot) BYML, the game's parameter and table format (.bgyml, .byml), read into a tree and written back (host/byml.c),
   for the typed patches the mods ship (host/mod_patch.h). Longshot's own, read and written with bounds: the bytes may come
   from a mod (a whole file it serves, or a pack it ships), so nothing in them is trusted.

   A document: "BY" (big-endian) or "YB" (little-endian), u16 version (2 to 7), u32 offset of the key table, u32 offset of
   the string table, u32 offset of the root (0: no root). A node is a byte of type and a 32-bit value: inline for a bool,
   an int, a float, a uint, a string (its index in the string table) and null; an offset for a container, a binary and the
   64-bit numbers. The key and string tables (type 0xC2): u24 count, count + 1 offsets from the table's start, the strings,
   sorted. An array (0xC0): u24 count, count type bytes, padding to 4, count values. A dictionary (0xC1): u24 count, count
   entries of u24 key index, u8 type, u32 value, sorted by key. A hash map (0x20 / 0x21): u24 count, count entries of a
   32-bit (64-bit) hash and a u32 value, then count type bytes.

   A container the document refers to several times (the game's tools share equal containers) is read as a copy each time:
   the tree has no sharing, and so the writer shares nothing (the file can grow; the size table follows its size). Limits:
   BYML_DEPTH containers inside each other and BYML_NODES nodes in all, so a small file whose containers refer to each other
   many times over cannot make a large tree; BYML_BYTES bytes of strings, keys and binaries copied in all, so one long string
   referred to many times cannot either. A dictionary or hash map out of its keys' order is read sorted (the writer keeps
   them so); one with a key twice is refused. Not read: binary nodes with an alignment (0xA2) and any type not named here. */
#pragma once
#include <stddef.h>
#include <stdint.h>

enum {
    BYML_STRING = 0xA0, BYML_BINARY = 0xA1, BYML_ARRAY = 0xC0, BYML_DICT = 0xC1, BYML_HASH32 = 0x20, BYML_HASH64 = 0x21,
    BYML_BOOL = 0xD0, BYML_INT = 0xD1, BYML_FLOAT = 0xD2, BYML_UINT = 0xD3, BYML_INT64 = 0xD4, BYML_UINT64 = 0xD5,
    BYML_DOUBLE = 0xD6, BYML_NULL = 0xFF,
};
enum { BYML_DEPTH = 64, BYML_NODES = 1 << 20, BYML_MAX = 64u << 20, BYML_BYTES = 64u << 20 };

typedef struct BymlNode BymlNode;
struct BymlNode {
    uint8_t type;
    uint64_t bits;          /* a scalar's bits: bool 0/1, int and uint their 32 bits, float its IEEE bits, the 64-bit ones theirs */
    char *str;              /* a string (NUL-terminated), a binary's bytes */
    size_t len;             /* a string's or binary's length */
    int n, cap;             /* a container's children */
    BymlNode **items;
    char **keys;            /* a dictionary's keys, items[i]'s */
    uint64_t *hashes;       /* a hash map's keys */
};

typedef struct {
    int big_endian, version;
    BymlNode *root;         /* NULL: a document with no root */
} Byml;

/* data[0..n) read into b: 1, or 0 with *why (a constant) */
int byml_read(const uint8_t *data, size_t n, Byml *b, const char **why);
/* b as a document in its byte order and version (malloc'd), NULL when it would be over BYML_MAX or memory ran out */
uint8_t *byml_write(const Byml *b, size_t *n);
void byml_free(Byml *b);

/* nodes */
BymlNode *byml_new(uint8_t type);
void byml_node_free(BymlNode *node);
BymlNode *byml_copy(const BymlNode *node);
/* a dictionary's child of key, a hash map's of hash, an array's at index: its place, -1 none */
int byml_dict_find(const BymlNode *dict, const char *key);
int byml_hash_find(const BymlNode *map, uint64_t hash);
/* child put in at place `at` (the array's, or the end), under key (a dictionary: kept sorted, so `at` is not used) or hash
   (a hash map, kept sorted); 1, 0 out of memory or a key that is there already */
int byml_insert(BymlNode *container, int at, const char *key, uint64_t hash, BymlNode *child);
/* the child at place i taken out and freed */
void byml_remove(BymlNode *container, int i);
/* 1 when the two trees are the same */
int byml_equal(const BymlNode *a, const BymlNode *b);
