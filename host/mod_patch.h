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
   Other keys of the object or an op are an error, except "description" and keys starting with '$'.

   Three more kinds, each a file with its own key in place of "ops" (one kind a file; docs/modding/files.md):

   - "rows": rows of a data table, by its key column ("column", "__RowId" when left out: the game's RSDB tables, an
     array of dictionaries sorted by that column). add puts a new row in at its sorted place, from "value" (the whole row)
     or "from" (a copy of the row of that key, then "set": an object of path: value inside the row, each set where the row
     has it, else added; the copy's ActorName, when it names the row copied, names the new row); set changes "path" inside the row of "key"; remove takes the row out. A row's key is a string:
       { "target": "RSDB/ActorInfo.Product.111.rstbl.byml.zs",
         "rows": [ { "op": "add", "key": "Obj_New", "from": "Obj_Rupee_Blue", "set": { "ModelVariationFmabFrame": 3.0 } } ] }
   - "placements": actors placed in a map's file (Banc/<map>/<file>.bcett.byml.zs: a dictionary whose "Actors" is an
     array of dictionaries, each with its 64-bit "Hash"), by that hash, written as "0x" and 16 hex digits (JSON numbers
     cannot hold 64 bits). add appends "value" with its "Hash" and "Phive"/"Placement"/"ID" set to the hash (a hash the
     file has already does not apply), its Translate, Rotate and Scale numbers as floats; set changes "path" inside the
     placement; remove takes it out.
   - "texts": entries of a message file (MSBT) inside a text archive (Mals/<language>.Product.<n>.sarc.zs), by label:
     "file" names the member ("ActorMsg/PouchContent.msbt"); set gives the label "text" (added when it has none), remove
     takes the label out. host/mod_text.c applies them; the others host/mod_patch.c.

   Each op of these has a path for conflicts and the log: the key (escaped as a JSON pointer's part), then the op's own
   path inside the row or placement: "Obj_New/ModelVariationFmabFrame", "0x0011223344556677/Translate", "X_Name". So
   two mods adding one row, or setting one row's field or one label, to different values are a conflict as two keys are. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "byml.h"

enum { MOD_PATCH_MAX = 1 << 20, MOD_PATCH_OPS = 10000, MOD_PATCH_DEPTH = 64, MOD_PATCH_PARTS = 64 };
enum { MOD_PATCH_SET = 1, MOD_PATCH_ADD, MOD_PATCH_REMOVE };
enum { MOD_PATCH_KEYS = 0, MOD_PATCH_ROWS, MOD_PATCH_PLACEMENTS, MOD_PATCH_TEXTS };   /* ModPatch.kind */
enum { MOD_PATCH_KEY_MAX = 256 };   /* bytes of a row's key or a text's label */

typedef struct ModJson ModJson;   /* a JSON value (mod_patch.c) */

typedef struct {
    int op;              /* MOD_PATCH_* */
    char *path;          /* as written, for the log and conflicts */
    char **parts;        /* its parts, unescaped */
    int nparts;
    ModJson *value;      /* set, add */
    int type;            /* a BYML_* type named by "type", 0 none */
    /* rows, placements and texts: */
    char *key;           /* the row's key, the placement's hash as written ("0x..."), the text's label; NULL for keys */
    uint64_t hash;       /* (placements) the hash */
    char *from;          /* (rows: add) the row copied, NULL none; value is then the "set" object */
} ModPatchOp;

typedef struct {
    char *target;
    ModPatchOp *ops;
    int nops;
    ModJson *json;       /* (the whole text, the values point into it) */
    int kind;            /* MOD_PATCH_KEYS ("ops"), _ROWS, _PLACEMENTS, _TEXTS */
    char *column;        /* (rows) the key column */
    char *file;          /* (texts) the message file inside the archive */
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

/* uses[0..n)'s ops applied to doc, in order (keys, rows and placements: a texts patch's ops are each failed here, as
   host/mod_text.c applies them to a text archive). An op that does not apply (its path is not there, a value that does not fit)
   is left out: failed(use, op, why, ctx). Returns the ops applied */
typedef void ModPatchFailed(int use, int op, const char *why, void *ctx);
int mod_patch_apply(Byml *doc, const ModPatchUse *uses, int n, ModPatchFailed *failed, void *ctx);

/* the last op of p whose path is path, or one inside it, or one it is inside (by their text, '/' between parts): its index,
   -1 none. What a conflict's path is, for which patch's value is used in the end */
int mod_patch_touches(const ModPatch *p, const char *path);

/* a short name for a target in the log and the Mods tab: its file name up to its first '.' ("Octorok"), into out */
const char *mod_patch_short(const char *target, char *out, size_t cap);

/* ---- for the other kinds' applier and makers (host/mod_text.c, host/mod_content.c) */
/* a string's text and length: NULL when j is no string */
const char *mod_json_string(const ModJson *j, size_t *len);
/* a row's key, a label or a placement's text checked: UTF-8 with no control character, 1 to cap - 1 bytes. 1, or 0 */
int mod_patch_name_ok(const char *s, size_t n, size_t cap);
