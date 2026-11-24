/* The Skip title screen row's direct route through the game's NormalTitle script graph (oot_title_graph.h).

   The graph is found by structure rather than offsets: one BoolSelector fed by SeqQueryIsExistSave, one Sequential
   containing TitleToMainWithLoadSave.module, the title's three-child Sequential, its one button wait and result, and
   the unique two-step title UI teardown. Only the title Sequential's wait and result links change, to the teardown and
   saved-game load respectively. The selector and the title's setup therefore run as the game expects. */
#include "oot_title_graph.h"
#include <stdio.h>
#include <string.h>

enum { NODE_SIZE = 60, CMD_SIZE = 24 };
enum { KIND_SEQUENTIAL = 2, KIND_PARALLEL = 3, KIND_RESULT = 5, KIND_BOOL_SELECTOR = 7 };
enum { LINK_INPUT = 0, LINK_CHILD = 2, LINK_RESULT_INPUT = 4 };

typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t nodes, node_base, strings;
} Graph;

static int read_u32(const Graph *g, uint64_t at, uint32_t *out) {
    if (at + 4 > g->size) return 0;
    *out = (uint32_t)g->data[at] | (uint32_t)g->data[at + 1] << 8 |
           (uint32_t)g->data[at + 2] << 16 | (uint32_t)g->data[at + 3] << 24;
    return 1;
}

static void write_u32(uint8_t *at, uint32_t value) {
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
    at[2] = (uint8_t)(value >> 16);
    at[3] = (uint8_t)(value >> 24);
}

static const char *graph_string(const Graph *g, uint32_t offset) {
    const uint64_t at = (uint64_t)g->strings + offset;
    if (at >= g->size) return NULL;
    for (uint64_t i = at; i < g->size; i++) if (!g->data[i]) return (const char *)g->data + at;
    return NULL;
}

static uint64_t node_at(const Graph *g, uint32_t index) {
    return (uint64_t)g->node_base + (uint64_t)index * NODE_SIZE;
}

static int node_kind(const Graph *g, uint32_t index) {
    const uint64_t at = node_at(g, index);
    return at + 2 <= g->size ? g->data[at] | g->data[at + 1] << 8 : -1;
}

static const char *node_name(const Graph *g, uint32_t index) {
    uint32_t offset;
    return read_u32(g, node_at(g, index) + 8, &offset) ? graph_string(g, offset) : NULL;
}

static int same(const char *a, const char *b) { return a && b && !strcmp(a, b); }

/* The k-th link of one kind of node: its record, target and link name. */
static int graph_link(const Graph *g, uint32_t node, int kind, int index,
                      uint64_t *record, uint32_t *target, const char **name) {
    uint32_t body, at, name_offset;
    if (!read_u32(g, node_at(g, node) + 20, &body) || (uint64_t)body + 0xa4 > g->size) return 0;
    const uint8_t count = g->data[body + 0x90 + 2 * kind], first = g->data[body + 0x91 + 2 * kind];
    if (index >= count) return 0;
    if (!read_u32(g, (uint64_t)body + 0xa4 + 4u * (first + (unsigned)index), &at) ||
        !read_u32(g, at, target) || !read_u32(g, (uint64_t)at + 4, &name_offset) || *target >= g->nodes)
        return 0;
    *record = at;
    *name = graph_string(g, name_offset);
    return 1;
}

/* The True child of the one BoolSelector fed by SeqQueryIsExistSave. */
static int save_selector(const Graph *g, uint32_t node, uint32_t *true_target) {
    if (node_kind(g, node) != KIND_BOOL_SELECTOR) return 0;
    uint64_t record;
    uint32_t target;
    const char *name;
    int fed = 0, yes = 0, no = 0;
    for (int i = 0; graph_link(g, node, LINK_INPUT, i, &record, &target, &name); i++)
        fed |= same(node_name(g, target), "SeqQueryIsExistSave");
    for (int i = 0; graph_link(g, node, LINK_CHILD, i, &record, &target, &name); i++) {
        if (same(name, "True")) yes++, *true_target = target;
        else if (same(name, "False")) no++;
    }
    return fed && yes == 1 && no == 1;
}

/* A Sequential with TitleToMainWithLoadSave.module among its children. */
static int load_sequence(const Graph *g, uint32_t node) {
    if (node_kind(g, node) != KIND_SEQUENTIAL) return 0;
    uint64_t record;
    uint32_t target;
    const char *name;
    for (int i = 0; graph_link(g, node, LINK_CHILD, i, &record, &target, &name); i++)
        if (same(node_name(g, target), "TitleToMainWithLoadSave.module")) return 1;
    return 0;
}

/* The unique Parallel whose two children hide the title and stop its animation. */
static int title_screen_close(const Graph *g, uint32_t node) {
    if (node_kind(g, node) != KIND_PARALLEL) return 0;
    uint64_t record;
    uint32_t target;
    const char *name;
    int visible = 0, animation = 0, total = 0;
    for (int i = 0; graph_link(g, node, LINK_CHILD, i, &record, &target, &name); i++) {
        visible += same(node_name(g, target), "SeqOneShotSetScreenVisible");
        animation += same(node_name(g, target), "SeqOneShotRequestStopAnimationScreen");
        total++;
    }
    return total == 2 && visible == 1 && animation == 1;
}

/* The records and targets of the title's wait and result. 1 stock, 2 changed, 0 not the exact route. */
static int title_route(const Graph *g, uint32_t title, uint32_t destination,
                       uint64_t records[2], uint32_t targets[2], uint32_t *close) {
    uint64_t record[4];
    uint32_t target[4];
    const char *name;
    int count = 0, closes = 0;
    if (node_kind(g, title) != KIND_SEQUENTIAL) return 0;
    while (count < 4 && graph_link(g, title, LINK_CHILD, count, &record[count], &target[count], &name)) count++;
    if (count != 3) return 0;
    for (uint32_t i = 0; i < g->nodes; i++)
        if (title_screen_close(g, i)) closes++, *close = i;
    if (closes != 1) return 0;
    records[0] = record[1], records[1] = record[2];
    targets[0] = target[1], targets[1] = target[2];
    if (targets[0] == *close && targets[1] == destination) return 2;
    if (!same(node_name(g, targets[0]), "SeqExecuteWaitScreenButtonInput") ||
        node_kind(g, targets[1]) != KIND_RESULT)
        return 0;
    uint64_t input_record;
    uint32_t input_target;
    if (!graph_link(g, targets[1], LINK_RESULT_INPUT, 0, &input_record, &input_target, &name) ||
        input_target != targets[0] || graph_link(g, targets[1], LINK_RESULT_INPUT, 1, &input_record, &input_target, &name))
        return 0;
    return 1;
}

static int graph_locate(uint8_t *data, size_t size, Graph *g, uint32_t *title, uint32_t *destination,
                        char *why, size_t why_size) {
    uint32_t version = 0, commands = 0;
    *g = (Graph){data, size, 0, 0, 0};
    if (size < 0x74 || memcmp(data, "AIB ", 4) || !read_u32(g, 4, &version) || version != 0x408 ||
        !read_u32(g, 0x0c, &commands) || !read_u32(g, 0x10, &g->nodes) || !read_u32(g, 0x24, &g->strings) ||
        commands > 64 || g->nodes > 4096) {
        if (why) snprintf(why, why_size, "not a script graph of version 0x408");
        return 0;
    }
    g->node_base = 0x74 + commands * CMD_SIZE;
    if (node_at(g, g->nodes) > size || g->strings >= size) {
        if (why) snprintf(why, why_size, "its node table or strings lie past the file");
        return 0;
    }
    int selectors = 0, sequences = 0;
    for (uint32_t i = 0; i < g->nodes; i++) {
        uint32_t target;
        if (save_selector(g, i, &target)) selectors++, *title = target;
        if (load_sequence(g, i)) sequences++, *destination = i;
    }
    if (selectors != 1 || sequences != 1) {
        if (why) snprintf(why, why_size, "%d save selectors and %d saved-game load sequences (one of each wanted)",
                          selectors, sequences);
        return 0;
    }
    return 1;
}

int hos_oot_title_graph_patch(uint8_t *data, size_t size, char *why, size_t why_size, uint32_t old_nodes[2]) {
    if (why && why_size) why[0] = 0;
    Graph graph;
    uint32_t title = 0, destination = 0, close = 0;
    uint64_t records[2];
    uint32_t targets[2];
    if (!graph_locate(data, size, &graph, &title, &destination, why, why_size)) return 0;
    const int route = title_route(&graph, title, destination, records, targets, &close);
    if (!route) {
        if (why) snprintf(why, why_size, "the title wait, result or UI teardown did not match");
        return 0;
    }
    if (route == 2) {
        if (why) snprintf(why, why_size, "already changed");
        return 2;
    }
    if (old_nodes) old_nodes[0] = targets[0], old_nodes[1] = targets[1];
    write_u32(data + records[0], close);
    write_u32(data + records[1], destination);
    if (why) snprintf(why, why_size, "the title teardown now leads directly to the saved-game load");
    return 1;
}

int hos_oot_title_graph_unpatch(uint8_t *data, size_t size, const uint32_t old_nodes[2]) {
    if (!old_nodes) return 0;
    Graph graph;
    uint32_t title = 0, destination = 0, close = 0;
    uint64_t records[2];
    uint32_t targets[2];
    if (!graph_locate(data, size, &graph, &title, &destination, NULL, 0) ||
        title_route(&graph, title, destination, records, targets, &close) != 2 ||
        old_nodes[0] >= graph.nodes || old_nodes[1] >= graph.nodes ||
        !same(node_name(&graph, old_nodes[0]), "SeqExecuteWaitScreenButtonInput") ||
        node_kind(&graph, old_nodes[1]) != KIND_RESULT)
        return 0;
    uint64_t input_record;
    uint32_t input_target;
    const char *name;
    if (!graph_link(&graph, old_nodes[1], LINK_RESULT_INPUT, 0, &input_record, &input_target, &name) ||
        input_target != old_nodes[0] || graph_link(&graph, old_nodes[1], LINK_RESULT_INPUT, 1, &input_record, &input_target, &name))
        return 0;
    write_u32(data + records[0], old_nodes[0]);
    write_u32(data + records[1], old_nodes[1]);
    return 1;
}
