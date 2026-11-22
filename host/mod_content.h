/* (longshot) The content stage's data (Modding API spec 6.2, milestone M5 piece 6): what a mod's content module declares
   (longshot/content: items, actors, models, placements, texts, flags), the mod-owned names it gets, and the files the host makes
   of it (host/mod_content.c; the pack builder host/mod_content_pack.c). Plain C, no game state and no globals: the
   declarations are checked and turned into typed patches (mod_patch.h's rows, placements and texts) and pack specs, which
   host/mods.c then serves through the RomFS layers as the mod's own (host/romfs_merge.c). The fake game makes the same
   files of the same declarations (assets/modding/packages/mod-tools/lib/fake-content.js), and tests/mod_vectors/content.json
   holds both to it. Mod authors: assets/modding/docs/content.md; what the game defines: docs/dev/reference/content.md.

   Mod-owned names. A mod's word is "M" and 8 lower-case hex digits, the FNV-1a 32 of its id (owner/name): the same at every
   start and on every PC. A new actor's (or item's) game name is <category>_<word>_<id>: the category is the first part of
   the actor it copies, up to its first '_' (Obj, Enemy, Npc, Item...; "Mod" when it has none), as the game names its own,
   so code that tells actors apart by that part treats it as what it copies; the id is the mod's own (a letter, then
   letters and digits, at most MOD_CONTENT_ID bytes). At most 63 bytes in all, as the game's longest names (a 64-byte
   buffer, NUL included). No game name has a part "M" + 8 hex digits after its first (docs/dev/reference/content.md), so
   none is a game's; two mods whose ids hash to one word are refused at the second (mods.c says which). A model's name is
   <word>_<id>. A placement's id is the FNV-1a 64 of "longshot content place", the mod's id, the map's file and the id,
   each with a NUL after it: a 64-bit hash, as the game's are (a game's that equals it makes that placement not apply). A
   flag's name is <word>.<id> ("M1a2b3c4d.ChestOpened"), hashed as the game hashes its flags' names (a game flag of that
   hash makes it not apply).

   The stage's output, in a folder of its own (modcache/content/<key>/: host/modapi/content.c):
     patches/<x>.json typed patches: rows of the actor tables (ActorInfo, GameActorInfo, PouchActorInfo), the texts of
                      every language's archive, placements of each map file, the flags added to the flag list
                      (patches/flags.json, mod_patch.h "flags": never saved, SaveFileIndex -1)
     packs/<name>.txt each new actor's pack: "longshot content pack 1", "name <name>", "from <actor>", then
                      "component <ref> <file>" (packs/<name>/<ref>.json: an ops patch of that component's file, copied
                      from the actor it copies; a path may go on through a file the component names, "Work/...gyml", which
                      is then copied under the new name too), "add-file <ref> <member>" (a reference to a component file
                      of the pack), "add-from <ref> <actor>" (that actor's component, copied from its pack with the files
                      it needs), "remove <ref>" (the reference set to "", the game's own way to take a parent's component
                      away: refused when the actor's own behaviour trees have a node of its name), "tree <id> <file>
                      <member>" (trees/<name>.json: a behaviour tree of the pack copied and changed, host/mod_ainb.h, put in
                      as AI/<name>.ainb), "model <project> <fmdb>", and a skin's "skin-model <project>" (the ModelInfo's
                      ModelProjectName: <word>_<id>, FmdbName kept) and "skin <texture> <format> skins/<name>/<n>.png"
                      lines (the merged-file step makes the copied model with those textures: host/mod_assets.h)
     skins/<name>/<n>.png a skin's images, the mod's own files copied
     trees/<name>.json each tree's changes: {"tree": 1, "name", "from": "AI/<x>.ainb", "add": [...] (its new nodes, when
                      it has any: host/mod_ainb_add.h), "patch": [...]}
     romfs/...        the mod's own model and texture files, at the paths the game reads them (Model/, Tex/)
     plan.json        the declarations as the content module made them: {"content": 1, "mod": id, "decls": [...]}

   A tree's name is <word>_<id>.<kind> (its source's kind: "action.root"); a component change whose value is that name is
   written as the reference the game reads, "Work/AI/Root/<name>.ain" (its member found by its file name, as the game's own
   are: docs/dev/reference/actor-components.md). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "byml.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOD_CONTENT_VERSION 2   /* (the outputs' rules: a change makes every mod's outputs again) */
enum {
    MOD_CONTENT_ID = 24,          /* bytes of a declaration's id */
    MOD_CONTENT_NAME = 64,        /* a game name's buffer, its NUL included */
    MOD_CONTENT_DECLS = 1024,     /* declarations of one mod */
    MOD_CONTENT_DEF_MAX = 65536,  /* bytes of one declaration's JSON */
};

/* the mod's word: "M" + 8 hex digits, into out (10 bytes) */
void mod_content_word(const char *mod_id, char *out);
/* a placement's id (see above) */
uint64_t mod_content_place_hash(const char *mod_id, const char *file, const char *id);
/* 1 when id is a declaration's id: a letter, then letters and digits, 1 to MOD_CONTENT_ID bytes */
int mod_content_id_ok(const char *id);
/* A content flag named as a mod names its own content (items.grant's ":Rupee7"): ":id" is the caller's flag, "<mod>:id"
   another mod's (owner/name). Its game name ("M1a2b3c4d.id": the mod's word, a dot, the id) into out: 1, or 0 when ref
   is not one (no ":", an id that is not a declaration's, no caller for ":id", out too short). A name only: whether the
   game's list has that flag is the reader's to find */
int mod_content_flag_ref(const char *caller, const char *ref, size_t len, char *out, size_t cap);

typedef struct ModContent ModContent;
ModContent *mod_content_new(const char *mod_id, const char *default_language);
void mod_content_free(ModContent *c);
/* One declaration: kind "item", "actor", "model", "place", "text" or "flag", def its JSON text (an object). 1 with its result (a
   game name, a placement id, a label) in out, or 0 with why (cut to why_cap: which field and what is wrong) */
int mod_content_declare(ModContent *c, const char *kind, const char *def, size_t len, char *out, size_t cap, char *why,
                        size_t why_cap);
/* The declarations as plan.json's text (malloc'd), in their order: the content module's output, read back with
   mod_content_from_plan (each declared again, so a plan is checked as a script's calls are). NULL out of memory */
char *mod_content_plan(const ModContent *c, size_t *len);
ModContent *mod_content_from_plan(const char *mod_id, const char *default_language, const char *text, size_t len, char *why,
                                  size_t why_cap);
/* How many declarations, and the i-th's kind, id and result (its game name): for the runtime's names (items.grant of
   "owner/name:id") and the log */
int mod_content_count(const ModContent *c);
int mod_content_entry(const ModContent *c, int i, const char **kind, const char **id, const char **name);
/* 1 when a tree of c adds nodes (its "add"): the content stage then makes the game's tree schema (host/mod_ainb_add.h) */
int mod_content_adds_nodes(const ModContent *c);
/* The i-th declaration's k-th scripted component ("mymod.Flee", its "scripts"), NULL past the last: longshot/behaviour
   attaches them to the actor's game name */
const char *mod_content_script(const ModContent *c, int i, int k);

/* The game's files the outputs name, as this game has them (host/modapi/content.c lists them): the text archives
   ("Mals/USen.Product.110.sarc.zs"), the actor tables' paths and the flag list's ("GameData/GameDataList.Product.110.byml.zs")
   (NULL: the game has none) */
typedef struct {
    const char *const *mals;
    int nmals;
    const char *actor_info, *game_actor_info, *pouch_actor_info;
    const char *game_data_list;
} ModContentGame;
/* Each output file, by its path in the output folder ("patches/rows-ActorInfo.json"), its bytes; a mod's own file to copy
   (from: its path in the mod's folder, data NULL). Return 0 to stop */
typedef int ModContentPut(const char *rel, const uint8_t *data, size_t n, const char *from, void *ctx);
/* The outputs of c: 1, or 0 with why (put said stop, out of memory) */
int mod_content_outputs(const ModContent *c, const ModContentGame *g, ModContentPut *put, void *ctx, char *why, size_t why_cap);

/* (host/mod_content_pack.c) A new actor's pack: base (the decompressed pack of the actor it copies, as the layers serve
   it), spec (packs/<name>.txt's text) and its component patches (read(rel, &n, ctx): a patch file's text by its path in the
   output folder, malloc'd; NULL none; "pack:<actor>": that actor's pack, decompressed, for an add-from; "schema:ainb": the
   player's game's tree schema, for a tree that adds nodes, host/mod_ainb_add.h). Its new ActorParam
   (Actor/<name>.engine__actor__ActorParam.bgyml: $parent the copied actor's, Components its changed, added and removed
   references) and changed components (each the copied actor's file of that reference, patched, under the new name, with
   the files a change goes through), the components copied from other actors and the trees added to the copy. 1 with the
   pack (malloc'd), 0 with why */
typedef char *ModContentRead(const char *rel, size_t *n, void *ctx);
int mod_content_pack(const uint8_t *base, size_t base_n, const char *spec, size_t spec_n, ModContentRead *read, void *ctx,
                     uint8_t **out, size_t *out_n, char *why, size_t why_cap);
/* the spec's name and from (into the buffers): 1, or 0 when it is not a pack spec */
int mod_content_pack_names(const char *spec, size_t spec_n, char *name, size_t name_cap, char *from, size_t from_cap);
/* A pack spec's skin ("skin-model <project>" and "skin <texture> <format> <file>" lines, below): how many textures (into s,
   at most cap) with the skin's project; 0 none, -1 a line that is not one */
typedef struct ModContentSkin {
    char texture[128];   /* the game texture it replaces */
    char format[8];      /* "auto", "bc7" or "rgba8" */
    char file[300];      /* the image, by its path in the stage's folder */
} ModContentSkin;
enum { MOD_CONTENT_SKINS = 32 };
int mod_content_pack_skin(const char *spec, size_t spec_n, char *project, size_t project_cap, ModContentSkin *s, int cap);
/* the actors whose packs the spec copies components from (its add-from lines), each once: how many put in out */
int mod_content_pack_donors(const char *spec, size_t spec_n, char (*out)[MOD_CONTENT_NAME], int cap);
/* 1 when a behaviour tree (.ainb) of the pack has a node whose name holds the component's word as a CamelCase word
   ("LiftableRef": QueryLiftableIsBindState), with the node's name and its file; 0 none. What a removal is refused by */
int mod_content_tree_uses(const uint8_t *pack, size_t n, const char *ref, char *node, size_t node_cap, char *file, size_t file_cap);
/* An actor's component as the actor sees it: the file its reference names (through the actor's $parent chain; ref with or
   without "Ref"), merged over that file's own parents, "$parent" left out, into out (to byml_free); *file its member. 1, or
   0 with why (no such component, taken away, not in the pack) */
int mod_content_component(const uint8_t *pack, size_t n, const char *actor, const char *ref, Byml *out, char *file,
                          size_t file_cap, char *why, size_t why_cap);

#ifdef __cplusplus
}
#endif
