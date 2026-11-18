/* (longshot) HOS_OOT_BOOT_SAVE's change to the title's script graph (oot_title_graph.h).

   The game's flow is script graphs (.ainb, version 0x408) in the RomFS. What this reads of one, as worked out from the
   game's Sequence graphs (November 2026):
   - the header: the command count at +0x0c, the node count at +0x10, the string pool's offset at +0x24; then the
     commands (24 bytes each) from +0x74, then the nodes (60 bytes each);
   - a node: its kind (u16) at +0 (2 Sequential, 7 BoolSelector, 0 a class found by its name), its name (an offset into
     the string pool) at +8, its body's offset at +20;
   - a body: at +0x90 ten (count, first) byte pairs, the node's links by kind (0 an input's source, 2 a child), then from
     +0xa4 one u32 per link, the offset of its record: {the linked node u32, the link's name u32 (a string offset)}.
   Every offset is checked against the file's size before it is read. */
#include "oot_title_graph.h"
#include <stdio.h>
#include <string.h>

enum { KIND_SEQUENTIAL = 2, KIND_BOOL_SELECTOR = 7, LINK_INPUT = 0, LINK_CHILD = 2, NODE_SIZE = 60, CMD_SIZE = 24 };

typedef struct { const uint8_t *d; size_t n; uint32_t nodes, node_base, strings; } Graph;

static int u32_at(const Graph *g, uint64_t at, uint32_t *v) {
    if (at + 4 > g->n) return 0;
    *v = (uint32_t)g->d[at] | (uint32_t)g->d[at + 1] << 8 | (uint32_t)g->d[at + 2] << 16 | (uint32_t)g->d[at + 3] << 24;
    return 1;
}

/* A string of the pool, or NULL when it does not end inside the file. */
static const char *string_at(const Graph *g, uint32_t off) {
    const uint64_t at = (uint64_t)g->strings + off;
    if (at >= g->n || !memchr(g->d + at, 0, g->n - at)) return NULL;
    return (const char *)g->d + at;
}

static uint64_t node_at(const Graph *g, uint32_t i) { return g->node_base + (uint64_t)i * NODE_SIZE; }

static int node_kind(const Graph *g, uint32_t i) {
    const uint64_t at = node_at(g, i);
    return at + 2 <= g->n ? g->d[at] | g->d[at + 1] << 8 : -1;
}

static const char *node_name(const Graph *g, uint32_t i) {
    uint32_t off;
    return u32_at(g, node_at(g, i) + 8, &off) ? string_at(g, off) : NULL;
}

/* The k-th link of one kind of node i: where its record is, the node it names and its name. 0 when there is none. */
static int link_of(const Graph *g, uint32_t i, int kind, int k, uint64_t *record, uint32_t *target, const char **name) {
    uint32_t body;
    if (!u32_at(g, node_at(g, i) + 20, &body) || (uint64_t)body + 0xa4 > g->n) return 0;
    const uint8_t count = g->d[body + 0x90 + 2 * kind], first = g->d[body + 0x91 + 2 * kind];
    if (k >= count) return 0;
    uint32_t at, name_off;
    if (!u32_at(g, (uint64_t)body + 0xa4 + 4u * (first + (unsigned)k), &at) || !u32_at(g, at, target) ||
        !u32_at(g, (uint64_t)at + 4, &name_off) || *target >= g->nodes)
        return 0;
    *record = at, *name = string_at(g, name_off);
    return 1;
}

static int same(const char *a, const char *b) { return a && b && !strcmp(a, b); }

/* The selector's "True" child's record and its "False" child, when node i is a BoolSelector fed by SeqQueryIsExistSave. */
static int save_selector(const Graph *g, uint32_t i, uint64_t *true_record, uint32_t *true_target) {
    if (node_kind(g, i) != KIND_BOOL_SELECTOR) return 0;
    uint64_t record;
    uint32_t target;
    const char *name;
    int fed = 0, has_true = 0, has_false = 0;
    for (int k = 0; link_of(g, i, LINK_INPUT, k, &record, &target, &name); k++)
        fed |= same(node_name(g, target), "SeqQueryIsExistSave");
    for (int k = 0; link_of(g, i, LINK_CHILD, k, &record, &target, &name); k++) {
        if (same(name, "True")) has_true++, *true_record = record, *true_target = target;
        else if (same(name, "False")) has_false++;
    }
    return fed && has_true == 1 && has_false == 1;
}

/* Node i is a Sequential with TitleToMainWithLoadSave.module among its children. */
static int load_sequence(const Graph *g, uint32_t i) {
    if (node_kind(g, i) != KIND_SEQUENTIAL) return 0;
    uint64_t record;
    uint32_t target;
    const char *name;
    for (int k = 0; link_of(g, i, LINK_CHILD, k, &record, &target, &name); k++)
        if (same(node_name(g, target), "TitleToMainWithLoadSave.module")) return 1;
    return 0;
}

/* The selector's "True" record, its target and the load's Sequential, when both are found exactly once. 0: why says why */
static int locate(uint8_t *data, size_t size, Graph *g, uint64_t *true_record, uint32_t *true_target, uint32_t *dest,
                  char *why, size_t why_size) {
    *g = (Graph){data, size, 0, 0, 0};
    uint32_t version = 0, commands = 0;
    if (size < 0x74 || memcmp(data, "AIB ", 4) || !u32_at(g, 4, &version) || version != 0x408 ||
        !u32_at(g, 0x0c, &commands) || !u32_at(g, 0x10, &g->nodes) || !u32_at(g, 0x24, &g->strings) ||
        commands > 64 || g->nodes > 4096) {
        if (why) snprintf(why, why_size, "not a script graph of version 0x408");
        return 0;
    }
    g->node_base = 0x74 + commands * CMD_SIZE;
    if (node_at(g, g->nodes) > size || g->strings >= size) {
        if (why) snprintf(why, why_size, "its node table or strings lie past the end of the file");
        return 0;
    }
    int selectors = 0, sequences = 0;
    for (uint32_t i = 0; i < g->nodes; i++) {
        uint64_t record;
        uint32_t target;
        if (save_selector(g, i, &record, &target)) selectors++, *true_record = record, *true_target = target;
        if (load_sequence(g, i)) sequences++, *dest = i;
    }
    if (selectors != 1 || sequences != 1) {
        if (why)
            snprintf(why, why_size, "%d selectors on SeqQueryIsExistSave and %d sequences running TitleToMainWithLoadSave "
                     "(one of each wanted)", selectors, sequences);
        return 0;
    }
    return 1;
}

static void put_u32(uint8_t *at, uint32_t v) {
    at[0] = (uint8_t)v, at[1] = (uint8_t)(v >> 8), at[2] = (uint8_t)(v >> 16), at[3] = (uint8_t)(v >> 24);
}

int hos_oot_title_graph_patch(uint8_t *data, size_t size, char *why, size_t why_size, uint32_t *title_node) {
    if (why && why_size) why[0] = 0;
    Graph g;
    uint64_t true_record = 0;
    uint32_t true_target = 0, dest = 0;
    if (!locate(data, size, &g, &true_record, &true_target, &dest, why, why_size)) return 0;
    if (true_target == dest) {   /* (a file that came changed: nothing of ours to undo later, so title_node is not set) */
        if (why) snprintf(why, why_size, "already changed");
        return 2;
    }
    if (node_kind(&g, true_target) != KIND_SEQUENTIAL) {
        if (why) snprintf(why, why_size, "the selector's True child is not the title screen's Sequential");
        return 0;
    }
    put_u32(data + true_record, dest);
    if (title_node) *title_node = true_target;
    if (why) snprintf(why, why_size, "the save branch goes from node %u (the title screen) to node %u (the load)",
                      (unsigned)true_target, (unsigned)dest);
    return 1;
}

int hos_oot_title_graph_unpatch(uint8_t *data, size_t size, uint32_t title_node) {
    Graph g;
    uint64_t true_record = 0;
    uint32_t true_target = 0, dest = 0;
    if (!locate(data, size, &g, &true_record, &true_target, &dest, NULL, 0)) return 0;
    if (true_target != dest || title_node == dest || title_node >= g.nodes || node_kind(&g, title_node) != KIND_SEQUENTIAL)
        return 0;
    put_u32(data + true_record, title_node);
    return 1;
}
