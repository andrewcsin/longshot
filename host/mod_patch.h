/* (longshot) Typed patches, the first type: parameter keys (Modding API spec 6.1 "parameter files: patch operations on keys:
   set, add, remove, folded over the base in load order"). host/mod_patch.c; host/romfs_merge.c finds them in a mod's
   patches/ folder and applies them in the merged-file step; docs/modding/files.md is the mod author's guide.

   A patch file is one JSON object (RFC 8259, UTF-8, at most MOD_PATCH_MAX bytes):

     { "target": "Component/EnemyParam/Octorok.game__component__EnemyParam.bgyml",
       "ops": [ { "op": "set", "path": "Life", "value": 12 },
                { "op": "set", "path": "Speed", "value": 1.5, "type": "float" },
                { "op": "add", "path": "Drops/-", "value": { "Name": "Rupee", "Count": 1 } },
                { "op": "remove", "path": "Unused" } ] }

   "target" is a BYML file (.bgyml, .byml, either .zs-compressed): a RomFS path, or a path inside the packs (a pack member,
   patched in every pack that carries it). "ops" are applied in their order. A path names a node from the document's root,
   its parts between '/' (a leading '/' allowed; "~1" is a '/' and "~0" a '~' inside a part, as in a JSON pointer): a
   dictionary's key, an array's index, a hash map's key as a number (0x... or decimal).
   - set: the node at path takes value. A scalar keeps its type unless "type" names one; a number must fit it.
   - add: value is put in at path: under a new key of a dictionary or hash map, or into an array before the index ("-": at
     its end).
   - remove: the node at path is taken out.
   "type", where a value's type is not the node's or not plain from the JSON: bool, int (32-bit), uint, float, int64, uint64,
   double, string, null. Without it a new value is: a JSON integer an int (an int64 past 32 bits), another number a float,
   a string a string, true/false a bool, null a null, an array an array, an object a dictionary.
   Other keys of the object or an op are an error, except "description" and keys starting with '$'. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "byml.h"

enum { MOD_PATCH_MAX = 1 << 20, MOD_PATCH_OPS = 10000, MOD_PATCH_DEPTH = 64, MOD_PATCH_PARTS = 64 };
enum { MOD_PATCH_SET = 1, MOD_PATCH_ADD, MOD_PATCH_REMOVE };

typedef struct ModJson ModJson;   /* a JSON value (mod_patch.c) */

typedef struct {
    int op;              /* MOD_PATCH_* */
    char *path;          /* as written, for the log and conflicts */
    char **parts;        /* its parts, unescaped */
    int nparts;
    ModJson *value;      /* set, add */
    int type;            /* a BYML_* type named by "type", 0 none */
} ModPatchOp;

typedef struct {
    char *target;
    ModPatchOp *ops;
    int nops;
    ModJson *json;       /* (the whole text, the values point into it) */
} ModPatch;

/* text[0..n) as a patch file: 1, or 0 with why (cut to cap: the place and what is wrong) and p empty */
int mod_patch_parse(const char *text, size_t n, ModPatch *p, char *why, size_t cap);
void mod_patch_free(ModPatch *p);

/* A target's patches in the layers' order (the mod lowest in the list last: its ops win) */
typedef struct {
    const ModPatch *patch;
    int layer;
} ModPatchUse;

/* the conflicts among uses[0..n): an op of a later use that writes where an op of an earlier use of another layer wrote
   (the same path, or one inside the other) to another effect: conflict(path, loser, winner, ctx) with the uses' places,
   once a path and pair. Two adds at an array's end ("-") both apply and are no conflict; the same set twice is none.
   Read from the ops alone, so it needs no document. Returns how many */
typedef void ModPatchConflict(const char *path, int loser, int winner, void *ctx);
int mod_patch_conflicts(const ModPatchUse *uses, int n, ModPatchConflict *conflict, void *ctx);

/* uses[0..n)'s ops applied to doc, in order. An op that does not apply (its path is not there, a value that does not fit)
   is left out: failed(use, op, why, ctx). Returns the ops applied */
typedef void ModPatchFailed(int use, int op, const char *why, void *ctx);
int mod_patch_apply(Byml *doc, const ModPatchUse *uses, int n, ModPatchFailed *failed, void *ctx);

/* the last op of p whose path is path, or one inside it, or one it is inside (by their text, '/' between parts): its index,
   -1 none. What a conflict's path is, for which patch's value is used in the end */
int mod_patch_touches(const ModPatch *p, const char *path);

/* a short name for a target in the log and the Mods tab: its file name up to its first '.' ("Octorok"), into out */
const char *mod_patch_short(const char *target, char *out, size_t cap);
