/* (longshot) AINB, the game's behaviour-tree files (.ainb, version 0x408): read with bounds, shown as JSON, and changed in
   place (host/mod_ainb.c), for the content stage's trees (content.tree, host/mod_content_pack.c) and a removal's check of
   what the actor's own trees use. Longshot's own, over bytes that may come from a mod's pack, so nothing in them is
   trusted. The format, read on the player's PC from every AINB of the game (docs/dev/reference/behaviour-trees.md):

     header, 0x74 bytes: "AIB ", u32 0x408, the file name (a string), the counts of commands, nodes, queries, attachments
       and outputs, then the sections' offsets: +0x20 blackboard, +0x24 string pool (to the end of the file), +0x2C
       immediate parameters, +0x34 inputs and outputs ...
     commands (0x18 each, at 0x74): name, GUID, root node (u16), u16
     nodes (0x3C each, after them): u16 type (0 a class of the game's code, named; others the built-ins, unnamed), u16
       index, u16 attachments, u8 flags, u8, name, murmur3 of the name, u32, body offset, ..., GUID
     a node's body: 6 (first, count) of immediate parameters by type (int, bool, float, string, vec3, user-defined), 12 of
       inputs and outputs (in and out of each type in turn), 10 (u8 count, u8 first) link groups by link type (2: its
       children), the link entries' offsets, the entries (u32 node, u32 name or index, extra words)
     immediate entries: name, flags, value (12 bytes; vec3 20); inputs: name, s16 source node, s16 source output, flags,
       value (16; vec3 24; user-defined 20). Flags 0x80000000|i: bound to blackboard entry i; 0xC2000000|i: an expression's
     blackboard: 7 slots (string, int, -, float, bool, vec3, pointer) of (u16 count, u16 first, u16 value offset, u16),
       then 8 bytes an entry (u32 name and bits, notes), then the defaults (4 bytes each, a vec3 12), then file references
     strings: NUL-terminated, each once; a new one goes at the end, where nothing after it moves.

   A change keeps the file's layout: a value is written where it is, a new string appended to the pool, so a file read
   and written with no change is the same bytes (checked on every AINB of the game on this PC; tests/test_mod_ainb.py on
   made-up files). New nodes (a tree's "add") go through the whole-file model instead (host/mod_ainb_model.h), appended
   after the tree's own so no index moves, each checked against the player's game's schema (host/mod_ainb_add.h); the
   changes are then made in place over that file, and may name the new nodes by their ids. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MOD_AINB_VERSION = 0x408, MOD_AINB_MAX = 16 << 20, MOD_AINB_GROW = 1 << 20 };

typedef struct ModAinb ModAinb;
/* data[0..n) read (copied: the file is the reader's), or NULL with why (where it is broken) */
ModAinb *mod_ainb_read(const uint8_t *data, size_t n, char *why, size_t why_cap);
void mod_ainb_free(ModAinb *a);
int mod_ainb_node_count(const ModAinb *a);
/* node i's name ("" for a built-in), NULL past the last */
const char *mod_ainb_node_name(const ModAinb *a, int i);
int mod_ainb_node_type(const ModAinb *a, int i);
/* The file as it is now (its changes made): its bytes, kept by a */
const uint8_t *mod_ainb_bytes(const ModAinb *a, size_t *n);
/* The file as JSON (malloc'd): {"version", "name", "category", "commands": [{"name", "root"}], "nodes": [{"index", "type",
   "name", "flags", "params": [{"type", "name", "flags", "value"}], "inputs": [{"type", "name", "from", "output", "flags",
   "value"}], "outputs": [{"type", "name"}], "links": [{"type", "to", "name"}]}], "blackboard": [{"type", "name",
   "value"}]}: what a mod's tree changes name. NULL out of memory */
char *mod_ainb_json(const ModAinb *a, size_t *len);

/* One change (content.tree's patch, host/mod_content.h): its op's JSON object as text. 1, or 0 with why (cut to cap):
     {"op": "param", "node": <index or name>, "name": <parameter>, "value": <number, bool, string or [x, y, z]>}
     {"op": "input", ...the same...}      an input's own value, used while it is not connected
     {"op": "blackboard", "name": <entry>, "value": ...}  its default
     {"op": "link", "node": ..., "link": <which of its children, 0...>, "to": <index or name>}
     {"op": "root", "command": <index or name>, "to": <node>}   the node a command starts at
   A node is its index, its name (one node of that name), a new node's id (a tree that gained nodes) or {"command": n}
   (the node command n starts at in the file read).
   A value takes the parameter's type (an int a whole number, a bool true or false, a vec3 [x, y, z]); a parameter bound
   to the blackboard or an expression, an input fed by another node and a user-defined value are refused (its source,
   not its value, is what the tree uses) */
int mod_ainb_change(ModAinb *a, const char *op, size_t len, char *why, size_t why_cap);
/* The file's own name (header +0x08) set to name (a new string): a copied tree is told from its source */
int mod_ainb_rename(ModAinb *a, const char *name);

/* (host/mod_content_pack.c) A content stage's tree: spec ({"tree": 1, "name", "from", "add": [...], "patch": [...]},
   mod_content.h's trees/<name>.json) applied to its "from" member of the pack (decompressed SARC), named "name": its new
   nodes (mod_ainb_add, against schema: the player's game's, modcache/ainb-schema.txt; NULL when none was made, which
   refuses an "add"), then its changes, then, when it gained nodes, mod_ainb_add_check. 1 with the file (malloc'd), 0 with
   why ("add[1] (wait): ...", "patch[0]: ...") */
int mod_ainb_tree(const uint8_t *pack, size_t pack_n, const char *spec, size_t spec_n, const char *schema, size_t schema_n,
                  uint8_t **out, size_t *out_n, char *why, size_t why_cap);

#ifdef __cplusplus
}
#endif
