/* (longshot) AINB 0x408 as a model: a whole behaviour tree read into its sections and written back with every offset
   computed again (host/mod_ainb_model.c), for a tree that gains nodes (content.tree's "add": host/mod_ainb.h). The in-place
   reader of host/mod_ainb.c stays what a tree's value changes go through; this is the layout a file that grows needs.

   Strict: every byte of the file belongs to exactly one part (no hole, none read twice), every section where the format's
   order puts it, the counts the header gives the ones the file has (its query count the nodes with flag bit 0), every
   node's index its place, every link entry inside its node's body. A file of the game read and written with no change is
   the same bytes (tests/test_mod_ainb.py; --files DIR --model on the player's own copies: all of them on this PC). The
   order the writer puts the sections in, back to back (an empty one at the next one's offset):

     header, commands, nodes, blackboard, node bodies, attachment index, attachments (16-byte entries, then their 100-byte
     bodies), immediate parameters (a table of 6 offsets, the 6 arrays), inputs and outputs (12 offsets, the 12 arrays),
     multi-inputs, resident updates (one absolute pointer per link of type 3, then the entries), preconditions,
     expressions ("EXB ", 0 when none), modules, entry strings, file hash, child replacement, a 0 word, enum resolve,
     the string pool (to the file's end).

   What holds an absolute offset, and so moves when the file grows: the header's section offsets, each node's body
   offset, each body's link-entry offsets, the immediate and io tables, each attachment's body offset and the resident
   section's pointers. Everything else is an index (of a node, a parameter, a blackboard entry) or a string's offset in
   the pool, which a node added at the end and a string appended to the pool leave as they are.

   Nothing in it is trusted: a file of a mod's pack is read with bounds, and refused (with where) when it is not one this
   writes back the same. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MOD_AINB_HEADER = 0x74, MOD_AINB_COMMAND = 0x18, MOD_AINB_NODE = 0x3C, MOD_AINB_BODY = 0xA4, MOD_AINB_NODES_MAX = 0x7FFE };

typedef struct { uint8_t *p; size_t n; } ModAinbBlob;

typedef struct {
    uint8_t rec[MOD_AINB_NODE];   /* the node's record, its body offset (+0x14) as read */
    ModAinbBlob body;             /* its body; the link entries' offsets (+0xA4...) relative to the body's start */
    int nlinks;                   /* its link entries (the sum of its 10 groups' counts) */
} ModAinbNode;

typedef struct ModAinbModel {
    uint32_t h[27];   /* the header's words from +0x08 (H_* below) */
    ModAinbBlob cmds, bb, attidx, imm[6], io[12], multi, resident, query, exb, module, action, hash, repl, x6c, enumr, pool;
    int has_exb;
    uint32_t nres;    /* the resident section's pointers (links of type 3) */
    ModAinbNode *nodes;
    uint32_t nnodes, cap_nodes;
    uint8_t (*atts)[16 + 100];   /* an attachment's entry, then its body */
    uint32_t natts;
} ModAinbModel;

/* the header's words, by their place in h (the file's +0x08 + 4 * place) */
enum {
    MOD_AINB_H_FILE, MOD_AINB_H_NCMD, MOD_AINB_H_NNODE, MOD_AINB_H_NQUERY, MOD_AINB_H_NATTACH, MOD_AINB_H_NOUT, MOD_AINB_H_BB,
    MOD_AINB_H_POOL, MOD_AINB_H_ENUM, MOD_AINB_H_IMM, MOD_AINB_H_RESIDENT, MOD_AINB_H_IO, MOD_AINB_H_MULTI, MOD_AINB_H_ATTACH,
    MOD_AINB_H_ATTIDX, MOD_AINB_H_EXB, MOD_AINB_H_REPL, MOD_AINB_H_QUERY, MOD_AINB_H_X50, MOD_AINB_H_X54, MOD_AINB_H_X58,
    MOD_AINB_H_MODULE, MOD_AINB_H_CAT, MOD_AINB_H_CATNUM, MOD_AINB_H_ACTION, MOD_AINB_H_X6C, MOD_AINB_H_HASH
};

/* data[0..n) read (copied), or NULL with why (which part is not where the format puts it) */
ModAinbModel *mod_ainb_model_read(const uint8_t *data, size_t n, char *why, size_t why_cap);
void mod_ainb_model_free(ModAinbModel *m);
/* the file of the model (malloc'd), every offset and count computed; NULL out of memory or over MOD_AINB_MAX */
uint8_t *mod_ainb_model_write(const ModAinbModel *m, size_t *n);

/* the string at pool offset off, NULL when it is not one */
const char *mod_ainb_model_str(const ModAinbModel *m, uint32_t off);
/* s's offset in the pool (found, or appended at its end: nothing moves), -1 out of memory */
int64_t mod_ainb_model_string(ModAinbModel *m, const char *s);
/* a node appended (its record and body copied; its index set to its place): its index, -1 out of memory or too many */
int64_t mod_ainb_model_append(ModAinbModel *m, const uint8_t rec[MOD_AINB_NODE], const uint8_t *body, size_t body_n, int nlinks);
/* the node's links of type lt (2: its children): how many, and the k-th's entry bytes (in its body) and size */
int mod_ainb_model_links(const ModAinbModel *m, uint32_t node, int lt, int k, const uint8_t **entry, size_t *size);

/* 1 when node a of x and node b of y are the same: the record (its body offset aside), the body, and the immediate
   parameters, inputs and outputs it names, byte for byte */
int mod_ainb_model_same_node(const ModAinbModel *x, uint32_t a, const ModAinbModel *y, uint32_t b);

#ifdef __cplusplus
}
#endif
