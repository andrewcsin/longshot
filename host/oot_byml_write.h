/* (longshot) A BYML writer to match the reader host/oot_byml.h: a tree of nodes built in memory (or copied from a file the reader
   opened) and written as the game's own files are laid out, so that a file read into a tree and written again is the same bytes.
   Used by the map-lights feed (host/map_lights.c) to make the game's lighting files with an entry added or a value changed.

   THE LAYOUT (docs/map-data.md, "BYML"; checked byte for byte against the game's files by scripts/byml_write_check.py): a 16-byte
   header (`YB`, version 7, the offsets of the key table, the string table and the root; an empty table has offset 0); the key table
   and the string table, each the strings sorted by their bytes with no duplicate (a 0xC2 byte and the count in 3 bytes, count + 1
   offsets from the table's start, the zero-terminated strings, padded to 4); then every 64-bit value (s64, u64, f64) in traversal
   order, once per place it is used; then the containers, each followed by its child containers in order, depth first. A dictionary's
   entries are by key index, so by the keys' bytes; an array has a type byte per element, padded to 4, then a word each. Little
   endian: a file the reader took in big endian is written little endian.

   A node belongs to the document that made it and is used in one place of one tree (a node in two places is written twice,
   with its 64-bit values at the last place's slot). All of it is freed with the document. Nothing here reads a file or the game. */
#pragma once
#include "oot_byml.h"
#include <stddef.h>
#include <stdint.h>

typedef struct BymlW BymlW;
typedef struct BymlWNode BymlWNode;

#define BYML_F64 0xd6
#define BYML_NULL 0xff

/* The deepest tree bymlw_import takes and bymlw_write writes (a file the game ships is 6 deep) */
#define BYMLW_MAX_DEPTH 64

BymlW *bymlw_new(void);
void bymlw_free(BymlW *w);   /* NULL is fine */

/* Nodes: NULL when out of memory. A string is copied */
BymlWNode *bymlw_dict(BymlW *w);
BymlWNode *bymlw_array(BymlW *w);
BymlWNode *bymlw_string(BymlW *w, const char *s);
BymlWNode *bymlw_bool(BymlW *w, int v);
BymlWNode *bymlw_s32(BymlW *w, int32_t v);
BymlWNode *bymlw_u32(BymlW *w, uint32_t v);
BymlWNode *bymlw_f32(BymlW *w, float v);
BymlWNode *bymlw_s64(BymlW *w, int64_t v);
BymlWNode *bymlw_u64(BymlW *w, uint64_t v);
BymlWNode *bymlw_f64(BymlW *w, double v);
BymlWNode *bymlw_null(BymlW *w);

/* A dictionary's entry key set to value (replaces what the key had); an array gets value at its end. 1, or 0 when the node is not
   the right kind or memory ran out (the value is then still the caller's) */
int bymlw_set(BymlW *w, BymlWNode *dict, const char *key, BymlWNode *value);
int bymlw_push(BymlW *w, BymlWNode *arr, BymlWNode *value);
/* Removes a dictionary's key; 1 when it had it */
int bymlw_remove(BymlWNode *dict, const char *key);

/* Reading a tree: the type byte (BYML_*), the entries of a container, a dictionary's value for key (NULL when none), an array's
   element i (NULL beyond the end); the value of a scalar node, 0 / NULL / 0.0 for another kind */
uint8_t bymlw_type(const BymlWNode *n);
size_t bymlw_count(const BymlWNode *n);
BymlWNode *bymlw_get(const BymlWNode *dict, const char *key);
BymlWNode *bymlw_at(const BymlWNode *arr, size_t i);
const char *bymlw_text(const BymlWNode *n);                   /* a string node's text */
int bymlw_flag(const BymlWNode *n);                           /* a bool */
uint64_t bymlw_bits(const BymlWNode *n);                      /* the node's value bits: an integer as stored (an s32 as its 32 bits), a float's raw bits */
int bymlw_number(const BymlWNode *n, double *out);            /* any number node as a double; 0 for another kind */
/* A dictionary's i-th entry in its current order (insertion order until written): its key and value; 0 beyond the end */
int bymlw_entry(const BymlWNode *dict, size_t i, const char **key, BymlWNode **value);

/* A copy in w of the tree under node (of a file the reader opened). NULL when the tree is deeper than BYMLW_MAX_DEPTH, has a node the
   reader cannot place or a value it cannot read, or memory ran out */
BymlWNode *bymlw_import(BymlW *w, const Byml *b, BymlNode node);

/* The tree's bytes (malloc'd, *n their count), NULL for a root that is not a container, a tree too deep or too large (2 GB), or out
   of memory. A dictionary's entries are put in key order in place */
uint8_t *bymlw_write(BymlWNode *root, size_t *n);
