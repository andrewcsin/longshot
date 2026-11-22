/* Script mods' UI, the host's side (Modding API spec 11, the channel of assets/modding/docs/ui-channel.md): each mod's retained tree, the
   batches of ops its reconciler commits, the surfaces they are mounted on, the slots other mods fill, the snapshot the
   renderer draws, and the events the renderer gives back.

   Everything here but the two MkwVkHost functions runs on the game's main thread, at the acquire phase (like the rest of the
   runtime: host/modapi/modrt_internal.h):

     - a batch (modui_commit_json, or the script's commit()) is checked whole first, then applied, and a batch that breaks a
       rule or a cap changes nothing: it is refused, and the refusal is one of the mod's faults (modrt_fault);
     - modui_frame_begin, at the frame event (host/modapi/loader.c on_frame), hands each mod the events the renderer posted
       since the last frame, through the sink its reconciler registered;
     - modui_frame_end, after the update event and the reap of stopped mods (on_update), builds one immutable snapshot of
       every mounted tree, composed across mods, when anything changed, and publishes it.

   The renderer (gpu/vk/vk_modui.cpp) takes it with MkwVkHost.ui_snapshot on the thread that presents: a pointer handed over
   with an atomic exchange, no lock. Its events come back through MkwVkHost.ui_post (any thread; a short spin lock).

   With no script mod nothing here runs: no allocation, no snapshot; ui_snapshot is one relaxed load that returns NULL
   (docs/dev/reference/parity-gates.md, gate 5). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "quickjs.h"

#include "../../gpu/vk/modui_snapshot.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The caps of the channel (the UI contract; values to be tuned). A batch over one is refused whole */
#define MODUI_NODES 2000          /* nodes a mod has at once: the spec's 12.6, 2,000 elements (a string's Text counts) */
/* ops in one batch: a full tree sent at once (a resync) is some 3 a node (create, text, insert) and a mount a root, so 4
   a node; mod_json_parse_members takes this many values in one array of the batch */
#define MODUI_OPS (4 * MODUI_NODES + 192)
#define MODUI_TEXT_BYTES 4096     /* a Text's text, a TextInput's value */
#define MODUI_PROPS_BYTES 8192    /* one node's props, as counted by ui.c (props_bytes) */
#define MODUI_DEPTH 64            /* a tree's depth, root included; also the composed depth across slots */
#define MODUI_WINDOWS 4           /* windows a mod has mounted */
#define MODUI_HUD_ROOTS 8         /* HUD roots a mod has mounted */
#define MODUI_SLOT_FILLS 16       /* roots a mod has mounted into slots (its own guard: the contract names none) */
#define MODUI_WORLD_ROOTS 64      /* World roots a mod has mounted (labels over things in the world) */
#define MODUI_WORLD_FAR 1000.0    /* metres: a World root's maxDistance at most (its default 30) */
#define MODUI_WORLD_METRES_MIN 0.05   /* metres: a World root's metres (its height in the world), at least and at most */
#define MODUI_WORLD_METRES_MAX 100.0
#define MODUI_SLOTS 64            /* slots a mod declares */
#define MODUI_BATCH_BYTES (1 << 20)   /* a batch's JSON text (host/mod_json.h MOD_JSON_MAX) */
/* A mod's first flush (its first render: every tree it mounted as it started, the reconciler's code run for the first
   time) is part of its start, as its entry module is: it may run this long, where a later one has MODRT_CALLBACK_NS, and
   its time is not counted in the frame's (MODRT_MOD_FRAME_FAULT_NS). assets/modding/docs/ui.md "Budgets" */
#define MODUI_FIRST_FLUSH_NS 50000000LL
#define MODUI_EVENTS 256          /* events waiting for the next frame, all mods together; more are dropped (and counted) */
/* A Canvas's draw list (the "draw" op, spec 11.2), and a mod's canvases together (the images' caps: ui_images.h) */
#define MODUI_CANVAS_CMDS 10000   /* commands of one canvas (spec 11.6) */
#define MODUI_DRAW_CMDS 20000     /* commands of a mod's canvases together */
#define MODUI_PATH_POINTS 1024    /* points of one path */
#define MODUI_CANVAS_POINTS 40000 /* points of one canvas's paths together */
#define MODUI_DRAW_TEXT 1024      /* bytes of one text command */
#define MODUI_CANVAS_TEXT 65536   /* bytes of one canvas's texts together */
#define MODUI_CLIP_DEPTH 16       /* clips inside each other */
#define MODUI_DRAW_COORD 16384.0  /* a coordinate's most (and least, negated), virtual px */
/* the values one array or object of a batch may hold (mod_json_parse_members): twice the ops or a canvas's commands, so that
   one over its cap is refused by name (the batch's 1 MiB bounds what is read) */
#define MODUI_MEMBERS (2 * (MODUI_OPS > MODUI_CANVAS_CMDS ? MODUI_OPS : MODUI_CANVAS_CMDS))

typedef struct ModRt ModRt;
typedef struct ModUi ModUi;

/* What a mod's commits cost since its UI was made (wall ns): the batch made into JSON text in the script's runtime
   (JS_JSONStringify), parsed by the host (mod_json), and applied to its tree (ui.c); and, for m NULL, the snapshots
   modui_frame_end built for every mod together. For the tests' profiles and the slow-flush warning's (ModRtCost) */
typedef struct {
    int64_t commits, ops, bytes;
    int64_t stringify_ns, parse_ns, apply_ns;
    int64_t snapshots, snapshot_ns, snapshot_nodes;
} ModUiCost;
/* 1 with *out filled, 0 when m has no UI */
int modui_cost(const ModRt *m, ModUiCost *out);
/* (longshot, inspect()) The nodes of m's UI that are live now, 0 when it has none */
int modui_nodes(const ModRt *m);

/* A batch of ops, as JSON text: [["create", id, type, props], ...] (assets/modding/docs/ui-channel.md). 1 when it was applied; 0 when it was
   refused (nothing changed; why says what, and the mod has a fault for it), or when the mod is stopped */
int modui_commit_json(ModRt *m, const char *text, size_t len, char *why, size_t why_cap);

/* An event for a mod, as its sink gets it. node: the mod's node id; kind: MKWVK_UI_EVENT_*; value as MkwVkUiEvent's */
typedef struct ModUiEvent {
    uint32_t node;
    int kind;                 /* MKWVK_UI_EVENT_* */
    int value_kind;           /* MKWVK_UI_VALUE_* */
    double a, b;
    const char *text;         /* valid during the sink's call */
    size_t text_len;
} ModUiEvent;
/* The name of an event kind as the reconciler gets it: "press", "change", "submit", "focus", "blur", "close", "layout" */
const char *modui_event_name(int kind);

/* The events of one frame for the mod, in the order the renderer posted them, n at least 1 */
typedef void (*ModUiEventSink)(ModRt *m, const ModUiEvent *events, int n, void *user);
/* The sink the mod's reconciler registers (the JS side of longshot/ui; modui_js_define's onEvents registers one of its own).
   NULL: the mod's events are dropped. The registration ends with the mod */
void modrt_ui_set_event_sink(ModRt *m, ModUiEventSink sink, void *user);

/* The runtime's: a mod's UI given back with it (runtime.c modrt_destroy, before its context goes): its arena, its mounts,
   what other mods' slots showed of it */
void modui_mod_gone(ModRt *m);
/* A mod's grants changed (host/modapi/perms.c): the next snapshot leaves out the mounts whose surface's permission it lost */
void modui_permissions_changed(void);
/* At the frame event, before the mods' frame callbacks: the events posted since the last frame, to their mods' sinks */
void modui_frame_begin(void);
/* At the end of the update round (after the update event's listeners, before the frame's writes are made): each mod's
   requestFlush function, once, in load order; a request made during that call is the next frame's */
void modui_update_end(void);
/* After the update event and modrt_reap: a new snapshot, when anything changed since the last */
void modui_frame_end(void);

/* ---- MkwVkHost's (host/rx_backend.c): the renderer's thread ---- */

/* The newest snapshot: the one returned before until a newer one is published (then the older is given back to the host).
   NULL while no mod has mounted anything. The renderer reads it until its next call, from one thread */
const MkwVkUiSnapshot *modui_host_snapshot(void);
/* An event of the renderer's, copied (its text too) for the next frame */
void modui_host_post(const MkwVkUiEvent *e);

/* ---- the script's side: the native part of the module longshot/ui ---- */

/* commit(ops), onEvents(fn) and requestFlush(fn) defined on obj (an object of the mod's context): 1, or 0 with the
   context's exception pending. The native part of the module longshot/ui (and its jsx-runtime), which is JavaScript the
   host ships (modapi/ui/runtime.js, made at the first import by host/modapi/ui_module.c).
   commit(ops): ops an array of ops (or its JSON text); true when applied, false when refused (a fault: the log says why).
   onEvents(fn): fn([[nodeId, eventName, payload], ...]) once a frame with the frame's events, under the callback budget.
   requestFlush(fn): fn() once, at the end of this frame's update round (modui_update_end), under the callback budget; a
   request made during that call counts for the next frame, as the fake game's (assets/modding/packages/mod-tools/lib/prelude.js).
   native.settings (useSetting's: longshot/settings' get, set and changed) is host/modapi/ui_module.c's, beside this */
int modui_js_define(ModRt *m, JSValueConst obj);

#ifdef __cplusplus
}
#endif
