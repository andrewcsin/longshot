/* (longshot) New nodes in a behaviour tree (content.tree's "add", host/mod_ainb_add.c), checked against the schema of the
   player's own game: what each node class of the game's trees takes, made on the player's PC from the game's files and
   never shipped (docs/dev/reference/behaviour-trees.md#adding-nodes).

   The schema. Made at the content stage, the first time a mod's tree adds nodes (host/modapi/content.c; nothing is read
   while no mod does: gate 5), into the game folder's modcache/ainb-schema.txt, from:
     - each category's NodeDefinition file (AI/, Logic/, Sequence/NodeDefinition/Node.Product.*.aidefn.byml.zs): a class's
       inputs (name, type, default) and its tags;
     - every tree of the RomFS (loose, and in every pack): each class's immediate parameters, inputs and outputs by name
       and type (one shape a class), its flags, its child slots, and the values its uses have (a parameter's default is
       the value its uses have most: the trees' own, not a guess).
   Text, a line a fact, sorted (so two builds of the same files are the same bytes):
       longshot ainb schema 1
       key <what it was made of>
       class <category> <name> <uses> <flags> <tags,...|->   a class a new node may be (a built-in: "#<type>", "#2" a sequence)
       deny <category> <name> <uses> <tags|-> <why>         a class of the trees that may not (why, in words)
       param <type> <name> <default>                         (under its class) an immediate parameter
       input <type> <name> <default|->                       an input: "-" none (a new node must give it)
       output <type> <name> <class|->                        an output (a pointer's class)
       slot <name>                                           a named child slot
       tree <member> <category> <0|1>                        a pack's tree (AI/<name>.ainb): 1 when it has a child-replacement table
   Types: int, bool, float, string, vec3, ptr. Values: an int in decimal, true or false, a float as its IEEE bits
   (0x3f800000), a string as JSON, a vec3 as three floats' bits joined by commas. longshot-mod types --game writes the same
   file from the same files (assets/modding/packages/mod-tools/lib/ainb.js), which the fake game checks a mod's tree against.

   Which classes a new node may be (the rest are "deny" lines, with why): the built-ins sequence (2), simultaneous (3), a
   bool selector (7), an int selector (1), a random selector (6); and a class of the game's code that the category's trees
   use (so the game registers it there), with one shape in all of them, no attachments, flags 0, no pointer parameter or
   input (those need a source), its NodeDefinition the trees' inputs, tagged OneShot, or Execute with Generic or Blackboard,
   and none of the Event tags, Flowchart, Debug or Query (a query is a selector's condition, which needs data links). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "mod_json.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOD_AINB_SCHEMA_FILE "ainb-schema.txt"   /* (modcache/'s) */
enum { MOD_AINB_ADD_MAX = 256 };                  /* nodes one tree adds */

/* ---- the schema made */
typedef struct ModAinbSchemaBuild ModAinbSchemaBuild;
ModAinbSchemaBuild *mod_ainb_schema_begin(void);
/* a category's NodeDefinition file (its BYML, decompressed): 1, 0 when it is not one */
int mod_ainb_schema_definitions(ModAinbSchemaBuild *b, const char *category, const uint8_t *byml, size_t n);
/* one tree of the RomFS: member its path in its pack ("AI/<name>.ainb"; NULL a loose file, not indexed as a tree) */
void mod_ainb_schema_tree(ModAinbSchemaBuild *b, const char *member, const uint8_t *data, size_t n);
/* the trees read, and those not (not a tree the model reads) */
void mod_ainb_schema_counts(const ModAinbSchemaBuild *b, int *trees, int *unread);
/* the schema's text (malloc'd, *n its length), key on its second line; b freed. NULL out of memory */
char *mod_ainb_schema_end(ModAinbSchemaBuild *b, const char *key, size_t *n);

/* ---- nodes added */
/* The nodes of add (content.tree's "add": an array of {id, kind | class, params, inputs, children, cases, default,
   weights}) appended to the tree src (after its own: no node of it moves), each checked against the schema (its text):
   its class one a new node may be in the tree's category, every parameter and input it names its class's and of its type,
   every parameter of its class written (its default where the mod gives none), its children the nodes its kind takes.
   A child is an existing node (its index, or its name when one node has it), another new node (its id), or { "command": n }
   (the node command n, its index or name, starts at in src). 1 with the file (malloc'd), 0 with why ("add[1] (wait): ...",
   naming the valid alternatives) */
int mod_ainb_add(const uint8_t *src, size_t n, const ModJson *add, const char *schema, size_t schema_n, uint8_t **out,
                 size_t *out_n, char *why, size_t why_cap);
/* The check of a tree that gained nodes: made (the file as it goes into the pack) read again with the model's strict
   reader, its counts exact, every child link, data link, input source and command root a node of it, its child links
   with no cycle, every one of its nadd new nodes reached from a command; and every node of src the mod did not name
   (touched[i] 0) the same as in src, byte for byte, with every section that holds no node the same (the blackboard's
   defaults aside when bb_changed). 1, or 0 with why */
int mod_ainb_add_check(const uint8_t *src, size_t n, const uint8_t *made, size_t made_n, int nadd, const uint8_t *touched,
                       int bb_changed, char *why, size_t why_cap);

#ifdef __cplusplus
}
#endif
