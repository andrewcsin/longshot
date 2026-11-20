/* Script mods' UI, the host's side (host/modapi/ui.c), with no game and no script: tests/test_modui.py builds it with
   host/mod_json.c and MODUI_NO_JS (the script's side, commit() and onEvents(), needs a QuickJS context: tests/test_modrt.py's
   runtime). Mods are ModRt records made here, in load order in modrt_running; a fault is counted, not acted on.

   Checked: nothing exists before the first commit (gate 5); a batch applied and its snapshot; the snapshot published is never
   changed by a later commit, and the handoff gives back the same snapshot until a newer one; each refusal (an unknown element
   or prop, a prop of another element, a bad value, CSS, World, an id used again before the ack, a cycle, a leaf parent, a Tab
   outside Tabs, text on a non-Text, every cap: text, props, depth, nodes, ops, windows, HUD roots, the settings page) is a
   fault and changes nothing, even after ops of the same batch were applied; set merges and null takes a prop off; slots
   filled by other mods in load order (and again in a new order), a duplicate slot name refused; HUD roots in load order with
   their region, anchor and margin; events delivered to the owning mod's sink in order, a window the player closed hidden at
   once and opened again by a mount, events past the queue's size dropped; a mod gone takes its roots out of other mods'
   slots; a stopped mod's commit is refused without a fault. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modapi/modrt_internal.h"
#include "modapi/ui.h"

static int faults;
static char last_fault[512];
void modrt_fault(ModRt *m, const char *where, const char *what) {
    (void)m;
    faults++;
    snprintf(last_fault, sizeof last_fault, "%s: %s", where, what);
}
void hos_log_at(int level, const char *fmt, ...) {
    (void)level, (void)fmt;
}
int64_t hos_now_ns(void) { return 0; }
ModRt **modrt_running;
int modrt_nrunning;

#define CHECK(x)                                                                                                            \
    do {                                                                                                                    \
        if (!(x)) {                                                                                                         \
            fprintf(stderr, "FAIL:%d %s (last fault: %s)\n", __LINE__, #x, last_fault);                                     \
            return 1;                                                                                                       \
        }                                                                                                                   \
    } while (0)

static ModRt *mod(const char *id) {
    ModRt *m = (ModRt *)calloc(1, sizeof *m);
    m->id = strdup(id);
    /* (the surfaces' permissions: a mod here may mount on all of them; one test takes them away) */
    m->granted = 1u << LSAPI_PERM_UI_HUD | 1u << LSAPI_PERM_UI_WINDOW | 1u << LSAPI_PERM_UI_SETTINGS;
    return m;
}

static int commit(ModRt *m, const char *json) {
    char why[512];
    return modui_commit_json(m, json, strlen(json), why, sizeof why);
}

/* A refused batch: 0, and one more fault */
static int refused(ModRt *m, const char *json) {
    const int before = faults;
    return !commit(m, json) && faults == before + 1;
}

static const MkwVkUiSnapshot *frame(void) {
    modui_frame_end();
    return modui_host_snapshot();
}

static const MkwVkUiNode *by_id(const MkwVkUiSnapshot *s, const char *mod_id, uint32_t id) {
    for (uint32_t i = 0; i < s->nnodes; i++)
        if (s->nodes[i].id == id && !strcmp(s->mods[s->nodes[i].mod].id, mod_id)) return &s->nodes[i];
    return NULL;
}
static int index_of(const MkwVkUiSnapshot *s, const MkwVkUiNode *n) { return (int)(n - s->nodes); }
static int surfaces(const MkwVkUiSnapshot *s, int kind) {
    int k = 0;
    for (uint32_t i = 0; i < s->nsurfaces; i++) k += s->surfaces[i].kind == kind;
    return k;
}
static uint32_t serial_of(const MkwVkUiSnapshot *s, const char *mod_id) {
    for (uint32_t i = 0; i < s->nmods; i++)
        if (!strcmp(s->mods[i].id, mod_id)) return s->mods[i].serial;
    return 0;
}

/* A batch built by repeating an op: fmt with %d, n times, from id first */
static char *repeat(const char *fmt, int first, int n) {
    size_t cap = (size_t)n * (strlen(fmt) + 24) + 8, o = 0;
    char *b = (char *)malloc(cap);
    b[o++] = '[';
    for (int i = 0; i < n; i++) o += (size_t)snprintf(b + o, cap - o, "%s", i ? "," : ""), o += (size_t)snprintf(b + o, cap - o, fmt, first + i);
    b[o++] = ']', b[o] = 0;
    return b;
}

static ModUiEvent got[512];
static char got_text[512][64];
static int ngot, sink_calls;
static void sink(ModRt *m, const ModUiEvent *evs, int n, void *user) {
    (void)m, (void)user;
    sink_calls++;
    for (int i = 0; i < n && ngot < 512; i++) {
        got[ngot] = evs[i];
        snprintf(got_text[ngot], sizeof got_text[ngot], "%.*s", (int)evs[i].text_len, evs[i].text ? evs[i].text : "");
        ngot++;
    }
}

int main(void) {
    /* ---- gate 5: nothing before the first commit ---- */
    CHECK(modui_host_snapshot() == NULL);
    modui_frame_begin();
    modui_frame_end();
    CHECK(modui_host_snapshot() == NULL);

    ModRt *a = mod("a"), *b = mod("b"), *c = mod("c");
    ModRt *run[3] = {a, b, c};
    modrt_running = run, modrt_nrunning = 3;

    /* ---- a batch, and its snapshot ---- */
    CHECK(commit(a, "[[\"create\",1,\"Window\",{\"title\":\"Hi\",\"width\":600,\"onClose\":true}],"
                    "[\"create\",2,\"Column\",{\"gap\":8,\"padding\":[4,6]}],[\"create\",3,\"Text\",null],[\"text\",3,\"hello\"],"
                    "[\"insert\",1,2,0],[\"insert\",2,3,0],[\"mount\",1,\"window\",{\"id\":\"main\"}]]"));
    CHECK(faults == 0);
    const MkwVkUiSnapshot *s1 = frame();
    CHECK(s1 && s1->version == MKWVK_UI_SNAPSHOT_VERSION && s1->nsurfaces == 1 && s1->nmods == 1);
    CHECK(s1->surfaces[0].kind == MKWVK_UI_SURFACE_WINDOW && !strcmp(s1->surfaces[0].key, "main") &&
          !strcmp(s1->surfaces[0].title, "Hi") && s1->surfaces[0].focus);
    const MkwVkUiNode *w = &s1->nodes[s1->surfaces[0].root];
    CHECK(w->type == MKWVK_UI_WINDOW && w->id == 1 && (w->flags & MKWVK_UI_FLAG_HAS_WIDTH) && w->width == 600 &&
          (w->events & MKWVK_UI_WANT_CLOSE) && w->parent == -1);
    const MkwVkUiNode *col = &s1->nodes[w->first];
    CHECK(col->type == MKWVK_UI_COLUMN && col->gap == 8 && (col->flags & MKWVK_UI_FLAG_HAS_GAP) && col->padding[0] == 4 &&
          col->padding[1] == 6 && col->padding[2] == 4 && col->padding[3] == 6 && col->next == -1);
    const MkwVkUiNode *t = &s1->nodes[col->first];
    CHECK(t->type == MKWVK_UI_TEXT && t->text_len == 5 && !strcmp(t->text, "hello") && t->parent == index_of(s1, col));
    CHECK(modui_host_snapshot() == s1);   /* (nothing newer: the same one) */

    /* ---- the snapshot is never the tree being edited ---- */
    CHECK(commit(a, "[[\"text\",3,\"changed\"]]"));
    CHECK(!strcmp(by_id(s1, "a", 3)->text, "hello"));
    CHECK(modui_host_snapshot() == s1);   /* (not published before the frame's end) */
    const MkwVkUiSnapshot *s2 = frame();
    CHECK(s2 && s2 != s1 && s2->serial > s1->serial && !strcmp(by_id(s2, "a", 3)->text, "changed"));
    CHECK(frame() == s2);   /* (nothing changed: no new snapshot) */

    /* ---- refusals: a fault each, nothing changed ---- */
    CHECK(refused(a, "[[\"create\",10,\"Marquee\",{}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",{\"onPress\":true}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",{\"color\":\"red\"}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",{\"fontFamily\":\"serif\"}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Button\",{\"onPress\":\"yes\"}]]"));
    CHECK(refused(a, "[[\"create\",10,\"Row\",{\"gap\":-1}]]"));
    CHECK(refused(a, "[[\"create\",10,\"World\",{}]]"));
    CHECK(refused(a, "[[\"create\",0,\"Text\",null]]"));
    CHECK(refused(a, "[[\"create\",1,\"Text\",null]]"));   /* (exists) */
    CHECK(refused(a, "[[\"jump\",1]]"));
    CHECK(refused(a, "{\"ops\":[]}"));
    CHECK(refused(a, "[[\"create\",10,\"Text\",null"));
    CHECK(refused(a, "[[\"mount\",1,\"world\",{}]]"));
    /* atomic: the first op was applied, the second refused: neither stays */
    CHECK(refused(a, "[[\"create\",10,\"Text\",{}],[\"insert\",3,10,0]]"));   /* (a Text holds no children) */
    CHECK(commit(a, "[[\"create\",10,\"Text\",{}]]"));                        /* (10 was never kept) */
    /* an id removed is used again only after the commit that removed it */
    CHECK(refused(a, "[[\"remove\",10],[\"create\",10,\"Text\",{}]]"));
    CHECK(commit(a, "[[\"text\",10,\"still here\"]]"));
    CHECK(commit(a, "[[\"remove\",10]]"));
    CHECK(commit(a, "[[\"create\",10,\"Row\",{}]]"));
    CHECK(refused(a, "[[\"create\",11,\"Column\",{}],[\"insert\",10,11,0],[\"insert\",11,10,0]]"));   /* (inside itself) */
    CHECK(refused(a, "[[\"create\",12,\"Tab\",{}],[\"insert\",2,12,0]]"));
    CHECK(refused(a, "[[\"create\",12,\"Tabs\",{}],[\"create\",13,\"Text\",null],[\"insert\",12,13,0]]"));
    CHECK(refused(a, "[[\"text\",2,\"a column has no text\"]]"));
    CHECK(refused(a, "[[\"insert\",2,1,0]]"));   /* (1 is mounted) */
    CHECK(refused(a, "[[\"mount\",3,\"hud\",null]]"));   /* (3 is in a tree) */
    CHECK(refused(a, "[[\"create\",14,\"Window\",{}],[\"mount\",14,\"hud\",null]]"));   /* (a Window on the HUD) */
    {   /* text: 4096 bytes, not 4097 */
        char *big = (char *)malloc(4200);
        memset(big, 'x', 4097);
        big[4097] = 0;
        char *op = (char *)malloc(4300);
        snprintf(op, 4300, "[[\"text\",3,\"%s\"]]", big);
        CHECK(refused(a, op));
        big[4096] = 0;
        snprintf(op, 4300, "[[\"text\",3,\"%s\"]]", big);
        CHECK(commit(a, op));
        free(big), free(op);
    }
    {   /* props: 64 options of 128 bytes are more than 8 KiB with the rest */
        char *op = (char *)malloc(16384);
        size_t o = (size_t)snprintf(op, 16384, "[[\"create\",15,\"Choice\",{\"options\":[");
        for (int i = 0; i < 64; i++) o += (size_t)snprintf(op + o, 16384 - o, "%s\"%0128d\"", i ? "," : "", i);
        snprintf(op + o, 16384 - o, "]}]]");
        CHECK(refused(a, op));
        free(op);
    }
    {   /* depth: 64 deep (the root and 63 more), not 65 */
        char *op = (char *)malloc(1 << 16);
        size_t o = (size_t)snprintf(op, 1 << 16, "[");
        for (int i = 0; i < 65; i++) o += (size_t)snprintf(op + o, (1 << 16) - o, "%s[\"create\",%d,\"Column\",null]", i ? "," : "", 100 + i);
        for (int i = 1; i < 65; i++) o += (size_t)snprintf(op + o, (1 << 16) - o, ",[\"insert\",%d,%d,0]", 99 + i, 100 + i);
        snprintf(op + o, (1 << 16) - o, "]");
        CHECK(refused(a, op));
        o = (size_t)snprintf(op, 1 << 16, "[");
        for (int i = 0; i < 64; i++) o += (size_t)snprintf(op + o, (1 << 16) - o, "%s[\"create\",%d,\"Column\",null]", i ? "," : "", 100 + i);
        for (int i = 1; i < 64; i++) o += (size_t)snprintf(op + o, (1 << 16) - o, ",[\"insert\",%d,%d,0]", 99 + i, 100 + i);
        snprintf(op + o, (1 << 16) - o, "]");
        CHECK(commit(a, op));
        free(op);
        CHECK(commit(a, "[[\"remove\",100]]"));   /* (the whole chain with it) */
        CHECK(commit(a, "[[\"create\",163,\"Text\",null],[\"remove\",163]]"));   /* (its ids free again) */
    }
    {   /* nodes: a mod's MODUI_NODES, not one more (live now: 1, 2, 3, 10) */
        char *op = repeat("[\"create\",%d,\"Text\",null]", 1000, MODUI_NODES - 4);
        CHECK(commit(a, op));
        free(op);
        CHECK(refused(a, "[[\"create\",9999,\"Text\",null]]"));
        op = repeat("[\"remove\",%d]", 1000, MODUI_NODES - 4);
        CHECK(commit(a, op));
        free(op);
        CHECK(commit(a, "[[\"create\",9999,\"Text\",null]]"));
    }
    {   /* ops: MODUI_OPS in a batch, not one more */
        char *op = repeat("[\"text\",3,\"%d\"]", 0, MODUI_OPS + 1);
        CHECK(refused(a, op));
        free(op);
        op = repeat("[\"text\",3,\"%d\"]", 0, MODUI_OPS);
        CHECK(commit(a, op));
        free(op);
    }
    {   /* a full tree in one batch, as a resync sends it: a Hud and MODUI_NODES - 1 Texts, each made, given its text and
           inserted, then the mount (3 ops a node and one: within MODUI_OPS) */
        ModRt *e = mod("e");
        const int n = MODUI_NODES - 1;
        size_t cap = (size_t)n * 96 + 256, o = 0;
        char *op = (char *)malloc(cap);
        o += (size_t)snprintf(op + o, cap - o, "[[\"create\",1,\"Hud\",{}]");
        for (int i = 0; i < n; i++)
            o += (size_t)snprintf(op + o, cap - o, ",[\"create\",%d,\"Text\",null],[\"text\",%d,\"t%d\"],[\"insert\",1,%d,0]",
                                  2 + i, 2 + i, i, 2 + i);   /* (0: last, in order) */
        o += (size_t)snprintf(op + o, cap - o, ",[\"mount\",1,\"hud\",{}]]");
        CHECK(o < cap && 3 * n + 2 <= MODUI_OPS);
        CHECK(commit(e, op));
        free(op);
        CHECK(refused(e, "[[\"create\",99999,\"Text\",null]]"));   /* (full) */
        CHECK(commit(e, "[[\"reset\"]]"));
    }
    /* windows: 4 (main and three more), a fifth refused, an id twice refused */
    CHECK(commit(a, "[[\"create\",21,\"Window\",{}],[\"create\",22,\"Window\",{}],[\"create\",23,\"Window\",{\"id\":\"w3\"}],"
                    "[\"mount\",21,\"window\",{\"id\":\"w1\"}],[\"mount\",22,\"window\",{\"id\":\"w2\",\"focus\":false}],"
                    "[\"mount\",23,\"window\"]]"));
    CHECK(refused(a, "[[\"create\",24,\"Window\",{}],[\"mount\",24,\"window\",{\"id\":\"w4\"}]]"));
    CHECK(commit(a, "[[\"unmount\",23]]"));
    CHECK(refused(a, "[[\"create\",24,\"Window\",{}],[\"mount\",24,\"window\",{\"id\":\"w1\"}]]"));
    CHECK(refused(a, "[[\"create\",24,\"Window\",{}],[\"mount\",24,\"window\",null]]"));   /* (no id) */
    /* HUD roots: 8, not 9 */
    {
        char *op = repeat("[\"create\",%d,\"Hud\",null]", 30, 9);
        CHECK(commit(a, op));
        free(op);
        op = repeat("[\"mount\",%d,\"hud\",null]", 30, 8);
        CHECK(commit(a, op));
        free(op);
        CHECK(refused(a, "[[\"mount\",38,\"hud\",null]]"));
        op = repeat("[\"unmount\",%d]", 30, 8);
        CHECK(commit(a, op));
        free(op);
    }
    /* the settings page: one */
    CHECK(commit(a, "[[\"create\",40,\"SettingsPage\",null],[\"mount\",40,\"settings\"]]"));
    CHECK(refused(a, "[[\"create\",41,\"Column\",null],[\"mount\",41,\"settings\"]]"));
    CHECK(commit(a, "[[\"remove\",40]]"));   /* (a mounted root removed: unmounted with it) */
    CHECK(commit(a, "[[\"create\",41,\"Column\",null],[\"mount\",41,\"settings\"]]"));

    /* ---- set merges; null takes a prop off ---- */
    CHECK(commit(a, "[[\"create\",20,\"Slider\",{\"label\":\"Volume\",\"min\":0,\"max\":10,\"value\":3,\"onChange\":true}],"
                    "[\"insert\",2,20,0],[\"set\",20,{\"value\":5,\"label\":null}]]"));
    CHECK(refused(a, "[[\"set\",20,{\"options\":[]}]]"));   /* (a Slider's: no options) */
    const MkwVkUiSnapshot *s3 = frame();
    const MkwVkUiNode *sl = by_id(s3, "a", 20);
    CHECK(sl && sl->value == 5 && sl->min == 0 && sl->max == 10 && !sl->label && (sl->events & MKWVK_UI_WANT_CHANGE));
    CHECK(surfaces(s3, MKWVK_UI_SURFACE_WINDOW) == 3 && surfaces(s3, MKWVK_UI_SURFACE_SETTINGS) == 1);

    /* ---- slots: other mods' roots, in load order ---- */
    CHECK(commit(a, "[[\"slot\",2,\"panel\"]]"));
    CHECK(refused(a, "[[\"slot\",10,\"panel\"]]"));   /* (the name is taken) */
    CHECK(refused(a, "[[\"slot\",3,\"x\"]]"));        /* (a Text holds nothing) */
    CHECK(commit(b, "[[\"create\",1,\"Text\",null],[\"text\",1,\"from b\"],[\"mount\",1,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}]]"));
    CHECK(commit(c, "[[\"create\",1,\"Text\",null],[\"text\",1,\"from c\"],[\"mount\",1,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}],"
                    "[\"create\",2,\"Text\",null],[\"mount\",2,\"slot\",{\"mod\":\"nobody\",\"name\":\"panel\"}]]"));
    CHECK(refused(c, "[[\"create\",3,\"Text\",null],[\"mount\",3,\"slot\",{\"mod\":\"a\"}]]"));
    const MkwVkUiSnapshot *s4 = frame();
    {
        const MkwVkUiNode *panel = by_id(s4, "a", 2);
        CHECK(panel && (panel->flags & MKWVK_UI_FLAG_SLOT));
        int kids[8], n = 0;
        for (int k = panel->first; k >= 0 && n < 8; k = s4->nodes[k].next) kids[n++] = k;
        CHECK(n == 4 && s4->nodes[kids[0]].id == 3 && s4->nodes[kids[1]].id == 20);   /* (its own first, as inserted) */
        CHECK(!strcmp(s4->mods[s4->nodes[kids[2]].mod].id, "b") && !strcmp(s4->nodes[kids[2]].text, "from b"));
        CHECK(!strcmp(s4->mods[s4->nodes[kids[3]].mod].id, "c") && !strcmp(s4->nodes[kids[3]].text, "from c"));
        CHECK(s4->nodes[kids[3]].parent == index_of(s4, panel));
        CHECK(!by_id(s4, "c", 2));   /* (a slot nobody declares: not shown) */
    }
    ModRt *run2[3] = {a, c, b};   /* (another load order: c's root before b's) */
    modrt_running = run2;
    CHECK(commit(a, "[[\"text\",3,\"again\"]]"));
    const MkwVkUiSnapshot *s5 = frame();
    {
        const MkwVkUiNode *panel = by_id(s5, "a", 2);
        int k = panel->first;
        k = s5->nodes[k].next, k = s5->nodes[k].next;
        CHECK(!strcmp(s5->mods[s5->nodes[k].mod].id, "c") && !strcmp(s5->mods[s5->nodes[s5->nodes[k].next].mod].id, "b"));
    }
    modrt_running = run;

    /* ---- the HUD: roots in load order with their region, anchor and margin ---- */
    CHECK(commit(b, "[[\"create\",5,\"Hud\",{\"region\":\"top-right\"}],[\"mount\",5,\"hud\",null]]"));
    CHECK(commit(c, "[[\"create\",5,\"Column\",null],[\"mount\",5,\"hud\",{\"region\":\"top-right\",\"anchor\":\"start\",\"margin\":10}]]"));
    CHECK(refused(c, "[[\"create\",6,\"Column\",null],[\"mount\",6,\"hud\",{\"corner\":\"top\"}]]"));
    const MkwVkUiSnapshot *s6 = frame();
    const int windows6 = surfaces(s6, MKWVK_UI_SURFACE_WINDOW);   /* (s6 is given back two snapshots later) */
    {
        int k = 0;
        const MkwVkUiSurface *h[2];
        for (uint32_t i = 0; i < s6->nsurfaces; i++)
            if (s6->surfaces[i].kind == MKWVK_UI_SURFACE_HUD && k < 2) h[k++] = &s6->surfaces[i];
        CHECK(k == 2 && !strcmp(s6->mods[h[0]->mod].id, "b") && !strcmp(s6->mods[h[1]->mod].id, "c"));
        CHECK(h[0]->region == MKWVK_UI_REGION_TOP_RIGHT && h[0]->anchor == MKWVK_UI_ALIGN_DEFAULT && h[0]->margin == 32);
        CHECK(h[1]->region == MKWVK_UI_REGION_TOP_RIGHT && h[1]->anchor == MKWVK_UI_ALIGN_START && h[1]->margin == 10);
        CHECK(s6->surfaces[0].kind == MKWVK_UI_SURFACE_HUD);   /* (the HUD first, then the windows, then the settings) */
    }

    /* ---- events: to the owning mod's sink, in order; a closed window hidden at once ---- */
    modrt_ui_set_event_sink(a, sink, NULL);
    const uint32_t sa = serial_of(s6, "a"), sb = serial_of(s6, "b");
    CHECK(sa && sb && sa != sb);
    MkwVkUiEvent e;
    memset(&e, 0, sizeof e);
    e.mod = sa, e.node = 20, e.kind = MKWVK_UI_EVENT_CHANGE, e.value_kind = MKWVK_UI_VALUE_NUMBER, e.a = 7;
    modui_host_post(&e);
    e.node = 1, e.kind = MKWVK_UI_EVENT_CLOSE, e.value_kind = MKWVK_UI_VALUE_NONE;
    modui_host_post(&e);
    e.mod = sb, e.node = 5, e.kind = MKWVK_UI_EVENT_PRESS;   /* (b has no sink: dropped) */
    modui_host_post(&e);
    e.mod = sa, e.node = 3, e.kind = MKWVK_UI_EVENT_SUBMIT, e.value_kind = MKWVK_UI_VALUE_TEXT, e.text = "typed", e.text_len = 5;
    modui_host_post(&e);
    modui_frame_begin();
    CHECK(sink_calls == 1 && ngot == 3);
    CHECK(got[0].node == 20 && got[0].kind == MKWVK_UI_EVENT_CHANGE && got[0].a == 7);
    CHECK(got[1].node == 1 && got[1].kind == MKWVK_UI_EVENT_CLOSE);
    CHECK(got[2].kind == MKWVK_UI_EVENT_SUBMIT && !strcmp(got_text[2], "typed") && !strcmp(modui_event_name(got[2].kind), "submit"));
    const MkwVkUiSnapshot *s7 = frame();
    CHECK(windows6 == 3 && surfaces(s7, MKWVK_UI_SURFACE_WINDOW) == windows6 - 1);
    for (uint32_t i = 0; i < s7->nsurfaces; i++) CHECK(!(s7->surfaces[i].key && !strcmp(s7->surfaces[i].key, "main")));
    CHECK(commit(a, "[[\"mount\",1,\"window\",{\"id\":\"main\"}]]"));   /* (mounted again: open again) */
    const MkwVkUiSnapshot *s8 = frame();
    CHECK(surfaces(s8, MKWVK_UI_SURFACE_WINDOW) == windows6);
    /* past the queue's size: dropped */
    ngot = 0;
    e.kind = MKWVK_UI_EVENT_PRESS, e.value_kind = MKWVK_UI_VALUE_NONE;
    for (int i = 0; i < MODUI_EVENTS + 40; i++) modui_host_post(&e);
    modui_frame_begin();
    CHECK(ngot == MODUI_EVENTS);
    ngot = 0;
    modui_frame_begin();
    CHECK(ngot == 0);

    /* ---- a mod gone: its roots out of the other mods' slots and the HUD ---- */
    modui_mod_gone(b);
    ModRt *run3[2] = {a, c};
    modrt_running = run3, modrt_nrunning = 2;
    e.mod = sb, e.node = 5, e.kind = MKWVK_UI_EVENT_PRESS;   /* (for a mod that is gone: dropped) */
    modui_host_post(&e);
    modui_frame_begin();
    const MkwVkUiSnapshot *s9 = frame();
    CHECK(s9 && !by_id(s9, "b", 1) && by_id(s9, "c", 1) && surfaces(s9, MKWVK_UI_SURFACE_HUD) == 1 && s9->nmods == 2);

    /* ---- a stopped mod: refused, no fault ---- */
    a->stopped = 1;
    const int before = faults;
    CHECK(!commit(a, "[[\"text\",3,\"x\"]]") && faults == before);
    a->stopped = 0;

    /* ---- the slots' cap: a removed slot leaves the count in its batch, and comes back when the batch is refused ---- */
    {
        ModRt *f = mod("f");
        char *op = (char *)malloc(1 << 16);
        size_t o = (size_t)snprintf(op, 1 << 16, "[");
        for (int i = 0; i < MODUI_SLOTS; i++)
            o += (size_t)snprintf(op + o, (1 << 16) - o, "%s[\"create\",%d,\"Row\",{}],[\"slot\",%d,\"s%d\"]", i ? "," : "",
                                  1 + i, 1 + i, i);
        snprintf(op + o, (1 << 16) - o, "]");
        CHECK(commit(f, op));
        free(op);
        CHECK(refused(f, "[[\"create\",900,\"Row\",{}],[\"slot\",900,\"more\"]]"));   /* (the cap) */
        /* removed and declared again in one batch: within the cap */
        CHECK(commit(f, "[[\"remove\",1],[\"create\",901,\"Row\",{}],[\"slot\",901,\"again\"]]"));
        /* a remove in a refused batch: the slot counts again after it */
        CHECK(refused(f, "[[\"remove\",2],[\"text\",2,\"x\"]]"));
        CHECK(refused(f, "[[\"create\",902,\"Row\",{}],[\"slot\",902,\"more\"]]"));
        CHECK(commit(f, "[[\"reset\"]]"));
        CHECK(commit(f, "[[\"create\",903,\"Row\",{}],[\"slot\",903,\"s0\"]]"));   /* (none counted after a reset) */
        /* a Window's id is a name, as mount's opts.id is */
        CHECK(refused(f, "[[\"create\",904,\"Window\",{\"id\":\"two words\"}]]"));
        CHECK(commit(f, "[[\"create\",904,\"Window\",{\"id\":\"w.1\"}],[\"mount\",904,\"window\"]]"));
    }

    /* ---- a refused batch puts back what it did to nodes that were there: their text, their place, their mount ---- */
    {
        ModRt *g = mod("g");
        ModRt *run4[4] = {a, b, c, g};
        modrt_running = run4, modrt_nrunning = 4;
        CHECK(commit(g, "[[\"create\",1,\"Hud\",{}],[\"create\",2,\"Column\",{}],[\"create\",3,\"Text\",null],"
                        "[\"text\",3,\"kept\"],[\"insert\",1,2,0],[\"insert\",2,3,0],[\"create\",4,\"Row\",{}],"
                        "[\"insert\",1,4,0],[\"mount\",1,\"hud\",{}],[\"create\",5,\"Window\",{\"id\":\"gw\"}]]"));
        const MkwVkUiSnapshot *before = frame();
        CHECK(before && by_id(before, "g", 3) && !strcmp(by_id(before, "g", 3)->text, "kept"));
        /* text changed, the Text moved under the Row, the Hud unmounted and the Window mounted, then a refusal */
        CHECK(refused(g, "[[\"text\",3,\"changed\"],[\"insert\",4,3,0],[\"unmount\",1],[\"mount\",5,\"window\"],"
                         "[\"text\",99,\"x\"]]"));
        CHECK(commit(g, "[[\"create\",6,\"Text\",null]]"));   /* (something to publish: the rest as it was) */
        const MkwVkUiSnapshot *after = frame();
        const MkwVkUiNode *t = after ? by_id(after, "g", 3) : NULL;
        CHECK(t && !strcmp(t->text, "kept") && t->parent == index_of(after, by_id(after, "g", 2)));
        int g_hud = 0, g_window = 0;
        for (uint32_t i = 0; i < after->nsurfaces; i++) {
            const char *owner = after->mods[after->surfaces[i].mod].id;
            if (!strcmp(owner, "g")) g_hud += after->surfaces[i].kind == MKWVK_UI_SURFACE_HUD,
                                     g_window += after->surfaces[i].kind == MKWVK_UI_SURFACE_WINDOW;
        }
        CHECK(g_hud == 1 && g_window == 0);
        /* the slot fills' cap: MODUI_SLOT_FILLS roots in slots, not one more */
        {
            char *op = (char *)malloc(1 << 16);
            size_t o = (size_t)snprintf(op, 1 << 16, "[");
            for (int i = 0; i < MODUI_SLOT_FILLS; i++)
                o += (size_t)snprintf(op + o, (1 << 16) - o, "%s[\"create\",%d,\"Text\",null],[\"mount\",%d,\"slot\","
                                      "{\"mod\":\"a\",\"name\":\"panel\"}]", i ? "," : "", 100 + i, 100 + i);
            snprintf(op + o, (1 << 16) - o, "]");
            CHECK(commit(g, op));
            free(op);
            CHECK(refused(g, "[[\"create\",200,\"Text\",null],[\"mount\",200,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}]]"));
        }
        /* a stopped mod: refused with no fault, even a batch that would be applied */
        g->stopped = 1;
        const int f0 = faults;
        CHECK(!commit(g, "[[\"create\",300,\"Text\",null]]") && faults == f0);
        g->stopped = 0;
        CHECK(commit(g, "[[\"reset\"]]"));
        frame();
        modrt_running = run, modrt_nrunning = 3;
    }

    /* ---- reset: every node of the mod's gone in one op (the reconciler's resync), journaled like the others ---- */
    {
        ModRt *d = mod("d");
        CHECK(commit(d, "[[\"create\",1,\"Hud\",{}],[\"create\",2,\"Text\",null],[\"insert\",1,2,0],"
                        "[\"create\",3,\"Row\",{}],[\"mount\",1,\"hud\",{}]]"));
        CHECK(refused(d, "[[\"reset\"],[\"text\",2,\"x\"]]"));     /* (removed by this batch) */
        CHECK(commit(d, "[[\"text\",2,\"still\"]]"));                 /* (the refused reset changed nothing) */
        CHECK(refused(d, "[[\"reset\",1]]"));
        CHECK(commit(d, "[[\"reset\"]]"));
        CHECK(refused(d, "[[\"text\",2,\"x\"]]") && refused(d, "[[\"remove\",3]]"));
        CHECK(commit(d, "[[\"create\",1,\"Hud\",{}],[\"mount\",1,\"hud\",{}]]"));   /* (its ids free again) */
        CHECK(commit(d, "[[\"reset\"],[\"create\",9,\"Hud\",{}],[\"mount\",9,\"hud\",{}]]"));
    }

    /* ---- the surfaces' permissions (spec 11.6): each surface its own, a slot any of the three; refused whole ---- */
    {
        ModRt *p = mod("p");
        p->granted = 1u << LSAPI_PERM_UI_HUD;
        CHECK(commit(p, "[[\"create\",1,\"Hud\",{}],[\"mount\",1,\"hud\",{}]]"));
        CHECK(refused(p, "[[\"create\",2,\"Window\",{\"id\":\"w\"}],[\"mount\",2,\"window\",{}]]"));
        CHECK(refused(p, "[[\"create\",3,\"SettingsPage\",{}],[\"mount\",3,\"settings\",{}]]"));
        CHECK(commit(p, "[[\"create\",4,\"Text\",null],[\"mount\",4,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}]]"));
        p->granted = 1u << LSAPI_PERM_UI_SETTINGS;
        CHECK(commit(p, "[[\"create\",5,\"SettingsPage\",{}],[\"mount\",5,\"settings\",{}]]"));
        CHECK(refused(p, "[[\"create\",6,\"Hud\",{}],[\"mount\",6,\"hud\",{}]]"));
        p->granted = 0;
        CHECK(refused(p, "[[\"create\",7,\"Text\",null],[\"mount\",7,\"slot\",{\"mod\":\"a\",\"name\":\"panel\"}]]"));
        CHECK(commit(p, "[[\"create\",8,\"Text\",null]]"));   /* (a tree not mounted needs nothing) */
        p->granted = 1u << LSAPI_PERM_UI_HUD | 1u << LSAPI_PERM_UI_SETTINGS;
        CHECK(commit(p, "[[\"reset\"]]"));
        frame();
    }

    printf("PASS: mods' UI, the host: batches, caps and refusals (%d faults), slots, the HUD, events, the snapshot's handoff\n",
           faults);
    return 0;
}
