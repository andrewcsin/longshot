/* Script mods' UI, the host's side: what it does and when is host/modapi/ui.h; the channel's rules for contributors are
   assets/modding/docs/ui-channel.md, and the design the Modding API spec's section 11.

   Each mod's tree lives in an arena of its own (ModUi): a pool of nodes, each node's props and text in blocks of its own, an
   index from the mod's node ids to the pool, and its mounts, all given back together when the mod goes (modui_mod_gone). A
   batch is applied op by op with an undo journal: an op that breaks a rule, or a cap reached, rolls the whole batch back, so a
   batch is applied whole or not at all. What a removed node held, and what a changed prop replaced, is freed only once the
   batch is kept; a removed node's id cannot be used again in the batch that removed it (the contract's "after the host's
   ack": the commit that removed it returned).

   The snapshot (gpu/vk/modui_snapshot.h) is built from the trees in one pass into one block, the mods in load order
   (modrt_running's), and published with an atomic exchange; the renderer takes it with another (modui_host_snapshot). A
   block the renderer has let go comes back on a lock-free stack and is freed at the next build, on the main thread. */
#include "ui.h"
#include "ui_images.h"
#include "modrt_internal.h"
#include "mod_json.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int name_ok(const char *s);

/* ---- the elements and their props (spec 11.4) ---- */

static const char *const type_names[MKWVK_UI_TYPE_COUNT] = {
    "", "Row", "Column", "Stack", "Grid", "Scroll", "Spacer", "Divider", "Tabs", "Tab", "Section",
    "Text", "Image", "Icon", "Badge", "Progress", "ButtonPrompt", "Canvas",
    "Button", "Toggle", "Choice", "Slider", "TextInput", "Keybind", "List",
    "Hud", "Window", "SettingsPage", "World", "DebugPage"};

#define E(t) (1u << MKWVK_UI_##t)
#define E_SURFACES (E(HUD) | E(WINDOW) | E(SETTINGS_PAGE) | E(WORLD) | E(DEBUG_PAGE))
#define E_CONTAINERS (E(ROW) | E(COLUMN) | E(STACK) | E(GRID) | E(SCROLL) | E(SECTION) | E(TABS) | E(TAB) | E(LIST))
#define E_INPUTS (E(BUTTON) | E(TOGGLE) | E(CHOICE) | E(SLIDER) | E(TEXT_INPUT) | E(KEYBIND) | E(LIST))
#define E_ELEMENTS ((((1u << MKWVK_UI_TYPE_COUNT) - 1) & ~1u) & ~E_SURFACES)
/* (the elements that hold children: the containers, the surfaces, and Button and Badge, whose children are their label) */
#define E_PARENTS (E_CONTAINERS | E_SURFACES | E(BUTTON) | E(BADGE))

/* the strings a node's props hold */
enum { S_LABEL, S_TITLE, S_PLACEHOLDER, S_HELP, S_UNIT, S_FOCUS_KEY, S_KEY, S_SRC, S_VALUE, S_ID, S_COUNT };

typedef enum { K_NUM, K_INT, K_BOOL, K_STR, K_ENUM, K_COLOR, K_PAD, K_GROW, K_EVENT, K_OPTIONS, K_VALUE, K_SIZE, K_AT, K_VEC,
               K_ICON } Kind;

enum {
    P_WIDTH, P_HEIGHT, P_GROW, P_GAP, P_PADDING, P_ALIGN, P_JUSTIFY, P_WRAP, P_COLUMNS, P_COLOR, P_SIZE, P_WEIGHT, P_OUTLINE,
    P_TITLE, P_LABEL, P_HELP, P_PLACEHOLDER, P_VALUE, P_MIN, P_MAX, P_STEP, P_UNIT, P_OPTIONS, P_SELECTED, P_MAX_LENGTH,
    P_DISABLED, P_FOCUS_KEY, P_AUTO_FOCUS, P_SRC, P_NAME, P_ACTION, P_KEY, P_REGION, P_ANCHOR, P_MARGIN, P_ID,
    P_AT, P_OFFSET, P_MAX_DISTANCE, P_FADE, P_OCCLUDE, P_BILLBOARD, P_METRES, P_FIT, P_TINT,
    P_ON_PRESS, P_ON_CHANGE, P_ON_SUBMIT, P_ON_FOCUS, P_ON_BLUR, P_ON_CLOSE, P_ON_LAYOUT,
    P_X, P_Y, P_RESIZABLE, P_FULLSCREEN, P_ON_MOVE, P_ON_RESIZE, P_ON_POINTER, P_TEXT_ALIGN, P_ON_OPEN, P_FOLLOW,
    P_COUNT
};

static const char *const align_names[] = {"start", "center", "end", "stretch", NULL};   /* (+1: MKWVK_UI_ALIGN_*) */
static const char *const justify_names[] = {"start", "center", "end", "between", "around", NULL};
static const char *const weight_names[] = {"regular", "bold", NULL};
static const char *const action_names[] = {"confirm", "back", "updown", "leftright", "tabs", "key", NULL};
static const char *const region_names[] = {"top-left", "top", "top-right", "left", "center", "right", "bottom-left", "bottom",
                                           "bottom-right", NULL};
static const char *const anchor_names[] = {"start", "center", "end", NULL};   /* (+1: MKWVK_UI_ALIGN_START..END) */
/* (MKWVK_UI_OCCLUDE_*; true is "hide" and false "none", as the spec's 10.2 writes it: occlude. "depth": drawn in the scene,
   each pixel tested against its depth: gpu/vk/vk_world_layer.h world_labels_publish) */
static const char *const occlude_names[] = {"hide", "fade", "none", "depth", NULL};
static const char *const fit_names[] = {"contain", "cover", "fill", "none", NULL};   /* (MKWVK_UI_FIT_*) */
static const char *const follow_names[] = {"none", "end", NULL};   /* ("end": MKWVK_UI_FLAG_FOLLOW_END) */
static const char *const icon_names[] = {MKWVK_UI_ICON_NAMES, NULL};               /* (MKWVK_UI_ICON_*) */
_Static_assert(sizeof icon_names / sizeof *icon_names == MKWVK_UI_ICON_COUNT + 1, "an icon's name for each MKWVK_UI_ICON_*");

typedef struct {
    const char *name;
    uint8_t kind;
    int8_t str;               /* K_STR: S_*, -1 none */
    double lo, hi;            /* K_NUM, K_INT, K_GROW, K_SIZE: the range; K_STR: the most bytes */
    const char *const *names; /* K_ENUM */
    uint32_t elems;           /* the elements that take it */
} Prop;

static const Prop props_table[P_COUNT] = {
    [P_WIDTH] = {"width", K_NUM, -1, 0, 8192, NULL, E_ELEMENTS | E(WINDOW)},
    [P_HEIGHT] = {"height", K_NUM, -1, 0, 8192, NULL, E_ELEMENTS | E(WINDOW)},
    [P_GROW] = {"grow", K_GROW, -1, 0, 64, NULL, E_ELEMENTS},
    [P_GAP] = {"gap", K_NUM, -1, 0, 512, NULL, E_CONTAINERS | E_SURFACES},
    [P_PADDING] = {"padding", K_PAD, -1, 0, 512, NULL, E_CONTAINERS | E_SURFACES | E(BUTTON) | E(BADGE)},
    [P_ALIGN] = {"align", K_ENUM, -1, 0, 0, align_names, E_CONTAINERS | E_SURFACES},
    [P_JUSTIFY] = {"justify", K_ENUM, -1, 0, 0, justify_names,
                   E(ROW) | E(COLUMN) | E(STACK) | E(SCROLL) | E(SECTION) | E(TAB) | E_SURFACES},
    [P_WRAP] = {"wrap", K_BOOL, -1, 0, 0, NULL, E(ROW) | E(COLUMN) | E(TEXT)},
    [P_COLUMNS] = {"columns", K_INT, -1, 1, 32, NULL, E(GRID)},
    [P_COLOR] = {"color", K_COLOR, -1, 0, 0, NULL, E(TEXT) | E(BADGE) | E(PROGRESS) | E(DIVIDER) | E(ICON) | E(SECTION)},
    [P_SIZE] = {"size", K_SIZE, -1, 0, 4096, NULL, E(TEXT) | E(ICON) | E(SPACER)},
    [P_WEIGHT] = {"weight", K_ENUM, -1, 0, 0, weight_names, E(TEXT)},
    [P_OUTLINE] = {"outline", K_BOOL, -1, 0, 0, NULL,
                   E(TEXT) | E(BADGE) | E(ROW) | E(COLUMN) | E(STACK) | E(GRID) | E(SCROLL) | E(SECTION) | E(HUD) | E(WORLD)},
    [P_TITLE] = {"title", K_STR, S_TITLE, 0, 256, NULL, E(SECTION) | E(TAB) | E(WINDOW) | E(DEBUG_PAGE)},
    [P_LABEL] = {"label", K_STR, S_LABEL, 0, 256, NULL, E(TOGGLE) | E(CHOICE) | E(SLIDER) | E(TEXT_INPUT) | E(KEYBIND)},
    [P_HELP] = {"help", K_STR, S_HELP, 0, 1024, NULL, E_INPUTS},
    [P_PLACEHOLDER] = {"placeholder", K_STR, S_PLACEHOLDER, 0, 256, NULL, E(TEXT_INPUT)},
    [P_VALUE] = {"value", K_VALUE, S_VALUE, -1e9, 1e9, NULL,
                 E(TOGGLE) | E(CHOICE) | E(SLIDER) | E(PROGRESS) | E(TEXT_INPUT) | E(KEYBIND)},
    [P_MIN] = {"min", K_NUM, -1, -1e9, 1e9, NULL, E(SLIDER)},
    [P_MAX] = {"max", K_NUM, -1, -1e9, 1e9, NULL, E(SLIDER) | E(PROGRESS)},
    [P_STEP] = {"step", K_NUM, -1, 0, 1e9, NULL, E(SLIDER)},
    [P_UNIT] = {"unit", K_STR, S_UNIT, 0, 16, NULL, E(SLIDER)},
    [P_OPTIONS] = {"options", K_OPTIONS, -1, 0, 0, NULL, E(CHOICE)},
    [P_SELECTED] = {"selected", K_INT, -1, 0, MODUI_NODES - 1, NULL, E(TABS) | E(LIST)},
    [P_MAX_LENGTH] = {"maxLength", K_INT, -1, 1, MODUI_TEXT_BYTES, NULL, E(TEXT_INPUT)},
    [P_DISABLED] = {"disabled", K_BOOL, -1, 0, 0, NULL, E_INPUTS},
    [P_FOCUS_KEY] = {"focusKey", K_STR, S_FOCUS_KEY, 0, 64, NULL, E_INPUTS},
    [P_AUTO_FOCUS] = {"autoFocus", K_BOOL, -1, 0, 0, NULL, E_INPUTS},
    [P_SRC] = {"src", K_STR, S_SRC, 1, MODUI_IMAGE_PATH, NULL, E(IMAGE)},
    [P_NAME] = {"name", K_ICON, S_SRC, 0, 64, icon_names, E(ICON)},
    [P_ACTION] = {"action", K_ENUM, -1, 0, 0, action_names, E(BUTTON_PROMPT)},
    [P_KEY] = {"key", K_STR, S_KEY, 0, 32, NULL, E(BUTTON_PROMPT)},
    [P_REGION] = {"region", K_ENUM, -1, 0, 0, region_names, E(HUD)},
    [P_ANCHOR] = {"anchor", K_ENUM, -1, 0, 0, anchor_names, E(HUD)},
    [P_MARGIN] = {"margin", K_NUM, -1, 0, 512, NULL, E(HUD)},
    [P_ID] = {"id", K_STR, S_ID, 1, 64, NULL, E(WINDOW)},
    [P_AT] = {"at", K_AT, -1, 0, 0, NULL, E(WORLD)},
    [P_OFFSET] = {"offset", K_VEC, -1, -100, 100, NULL, E(WORLD)},
    [P_MAX_DISTANCE] = {"maxDistance", K_NUM, -1, 0.5, MODUI_WORLD_FAR, NULL, E(WORLD)},
    [P_FADE] = {"fade", K_NUM, -1, 0, MODUI_WORLD_FAR, NULL, E(WORLD)},
    [P_OCCLUDE] = {"occlude", K_ENUM, -1, 0, 0, occlude_names, E(WORLD)},
    [P_BILLBOARD] = {"billboard", K_BOOL, -1, 0, 0, NULL, E(WORLD)},
    [P_METRES] = {"metres", K_NUM, -1, MODUI_WORLD_METRES_MIN, MODUI_WORLD_METRES_MAX, NULL, E(WORLD)},
    [P_FIT] = {"fit", K_ENUM, -1, 0, 0, fit_names, E(IMAGE)},
    [P_TINT] = {"tint", K_COLOR, -1, 0, 0, NULL, E(IMAGE)},
    [P_ON_PRESS] = {"onPress", K_EVENT, -1, MKWVK_UI_WANT_PRESS, 0, NULL, E(BUTTON) | E(LIST)},
    [P_ON_CHANGE] = {"onChange", K_EVENT, -1, MKWVK_UI_WANT_CHANGE, 0, NULL,
                     E(TOGGLE) | E(CHOICE) | E(SLIDER) | E(TEXT_INPUT) | E(KEYBIND) | E(LIST) | E(TABS)},
    [P_ON_SUBMIT] = {"onSubmit", K_EVENT, -1, MKWVK_UI_WANT_SUBMIT, 0, NULL, E(TEXT_INPUT)},
    [P_ON_FOCUS] = {"onFocus", K_EVENT, -1, MKWVK_UI_WANT_FOCUS, 0, NULL, E_INPUTS},
    [P_ON_BLUR] = {"onBlur", K_EVENT, -1, MKWVK_UI_WANT_BLUR, 0, NULL, E_INPUTS},
    [P_ON_CLOSE] = {"onClose", K_EVENT, -1, MKWVK_UI_WANT_CLOSE, 0, NULL, E(WINDOW) | E(DEBUG_PAGE)},
    [P_ON_LAYOUT] = {"onLayout", K_EVENT, -1, MKWVK_UI_WANT_LAYOUT, 0, NULL, E_ELEMENTS | E_SURFACES},
    /* (a window's place, its frame's top-left in the virtual space, and whether the player may resize it: the renderer
       keeps it on the screen; onMove and onResize tell the mod where the player dragged it, and to what size) */
    [P_X] = {"x", K_NUM, -1, 0, 8192, NULL, E(WINDOW)},
    [P_Y] = {"y", K_NUM, -1, 0, 8192, NULL, E(WINDOW)},
    [P_RESIZABLE] = {"resizable", K_BOOL, -1, 0, 0, NULL, E(WINDOW)},
    /* (the whole virtual screen, under the game's title bar: x, y, width, height and resizable unused while it is set) */
    [P_FULLSCREEN] = {"fullscreen", K_BOOL, -1, 0, 0, NULL, E(WINDOW)},
    [P_ON_MOVE] = {"onMove", K_EVENT, -1, MKWVK_UI_WANT_MOVE, 0, NULL, E(WINDOW)},
    [P_ON_RESIZE] = {"onResize", K_EVENT, -1, MKWVK_UI_WANT_RESIZE, 0, NULL, E(WINDOW)},
    [P_ON_POINTER] = {"onPointer", K_EVENT, -1, MKWVK_UI_WANT_POINTER, 0, NULL, E(CANVAS)},
    /* (a Text's lines across its box: a number in a column ends at its right edge) */
    [P_TEXT_ALIGN] = {"textAlign", K_ENUM, -1, 0, 0, anchor_names, E(TEXT)},
    /* (a debug page opened by the player: the Mods tab's Debug line, or its key; onClose, closed) */
    [P_ON_OPEN] = {"onOpen", K_EVENT, -1, MKWVK_UI_WANT_OPEN, 0, NULL, E(DEBUG_PAGE)},
    /* (a Scroll or a List kept at its end while it is at its end, as a log's view: the renderer's modui::follow_offset) */
    [P_FOLLOW] = {"follow", K_ENUM, -1, 0, 0, follow_names, E(SCROLL) | E(LIST)},
};
_Static_assert(P_COUNT <= 64, "UiProps.has holds a bit a prop");

#define OPTIONS_MAX 64            /* a Choice's options */
#define OPTION_BYTES 128          /* one option's text */
#define TEXT_SIZE_SMALL 21.0f     /* (the size tokens, virtual px: the Insert menu's 14, 18, 21 and 24 points at 1080 lines) */
#define TEXT_SIZE_BODY 27.0f
#define TEXT_SIZE_LARGE 32.0f
#define TEXT_SIZE_TITLE 36.0f

/* Where a World root is: a point (metres, the game's axes) or an actor (its handle's slot and generation), whose position
   the host reads each frame */
enum { AT_NONE, AT_POINT, AT_ACTOR };
typedef struct {
    uint8_t kind;             /* AT_* */
    double p[3];
    uint32_t id, gen;
} WorldAt;

/* A node's props: the numbers as the snapshot has them (n's strings unused), the strings here */
typedef struct UiProps {
    uint64_t has;             /* 1 << P_*: the props given */
    MkwVkUiNode n;
    char *s[S_COUNT];
    uint32_t slen[S_COUNT];
    char **options;
    int noptions;
    uint8_t region, anchor;   /* Hud (P_REGION, P_ANCHOR) */
    float margin;             /* Hud (P_MARGIN) */
    WorldAt at;               /* World (P_AT) */
    double offset[3];         /* World (P_OFFSET): metres added to at */
    float max_distance, fade; /* World (P_MAX_DISTANCE, P_FADE): metres */
    uint8_t occlude;          /* World (P_OCCLUDE): MKWVK_UI_OCCLUDE_* */
    uint8_t billboard;        /* World (P_BILLBOARD): it faces the camera (the only way a World root is drawn yet) */
    float metres;             /* World (P_METRES): its height in the world, metres; 0 its own size on the screen */
    float x, y;               /* Window (P_X, P_Y): its frame's top-left, virtual px */
    uint8_t resizable;        /* Window (P_RESIZABLE) */
    uint8_t fullscreen;       /* Window (P_FULLSCREEN) */
    ModUiImage *image;        /* Image (P_SRC): one of the tree's references to its image (ui_images.h) */
} UiProps;

/* ---- a mod's arena ---- */

typedef struct UiNode {
    uint32_t id;              /* 0: a free slot (next: the free list) */
    uint8_t type;
    uint8_t dead;             /* removed in the batch being applied: freed when it is kept */
    int32_t parent, first, last, prev, next;
    int32_t mount;            /* its mount (index into ModUi.mounts), -1 */
    UiProps *props;
    char *text;               /* Text's (NULL: "") */
    uint32_t text_len;
    char *slot;               /* the slot it declares, or NULL */
    struct UiDraw *draw;      /* Canvas: its draw list (the "draw" op), NULL none */
    int32_t snap;             /* (the snapshot being built: its index there) */
} UiNode;

enum { SURF_HUD = MKWVK_UI_SURFACE_HUD, SURF_WINDOW = MKWVK_UI_SURFACE_WINDOW, SURF_SETTINGS = MKWVK_UI_SURFACE_SETTINGS,
       SURF_WORLD = MKWVK_UI_SURFACE_WORLD, SURF_DEBUG = MKWVK_UI_SURFACE_DEBUG, SURF_SLOT = 8 };
#define MOUNTS (MODUI_WINDOWS + MODUI_HUD_ROOTS + 1 + 1 + MODUI_SLOT_FILLS + MODUI_WORLD_ROOTS)   /* (1 + 1: the settings
                                                                                                 page, the debug page) */
#define WORLD_DISTANCE 30.0f      /* a World root's maxDistance when it gives none, metres */

typedef struct UiMount {
    int32_t node;             /* the root's pool index; -1: a free mount */
    uint8_t surface;          /* SURF_* */
    uint8_t has_region, has_anchor, has_margin;
    uint8_t shown_alone;      /* (HUD: hideWithGame false, shown while the game hides its HUD) */
    uint8_t region, anchor, focus, closed;
    uint8_t emitting;         /* (being emitted into a snapshot: a slot inside it that it would fill is not filled again) */
    float margin;
    char *key, *title;        /* window */
    char *owner, *slot;       /* slot fill: the owning mod's id, and the slot's name */
    uint64_t order;           /* when it was mounted: a mod's surfaces in that order */
    uint64_t opened;
    /* World: its opts (over the World element's props), and where it was this frame (world_resolve) */
    uint8_t has_at, has_offset, has_max, has_fade, has_occlude;
    WorldAt at;
    double offset[3];
    float max_distance, fade;
    uint8_t occlude;          /* (MKWVK_UI_OCCLUDE_*) */
    float fx, fy, depth, alpha;
    float metres_px;          /* (its metres as virtual px at its point this frame; 0: its own size) */
    float point[3];           /* (its point this frame, at plus offset, metres: MkwVkUiSurface.point) */
    uint8_t visible;
    uint8_t occluded;         /* (the renderer says its point is behind the scene's depth: MKWVK_UI_EVENT_OCCLUDED) */
} UiMount;

#define HASH_SIZE 16384       /* (twice the nodes a batch can hold at once: the live ones and as many created after removals) */

struct ModUi {
    ModRt *m;
    uint32_t serial;
    UiNode *nodes;
    int32_t nnodes, capnodes, free_head;
    int live;                 /* nodes not dead */
    uint32_t *hkeys;          /* the index: id -> pool slot (0 key: empty) */
    int32_t *hvals;
    UiMount mounts[MOUNTS];
    int nslots;               /* slots declared */
    ModUiEventSink sink;
    void *sink_user;
    JSValue js_events;        /* onEvents's function (JS_UNDEFINED none) */
    JSValue js_flush;         /* requestFlush's function, called at the end of this frame's update round (JS_UNDEFINED none) */
    int flushed;              /* a flush was called: the next is no longer the first (MODUI_FIRST_FLUSH_NS) */
    int64_t commit_ns;        /* (the time its commits took in this flush: the first flush's line says it) */
    int commit_ops;
    size_t commit_bytes;
    ModUiCost cost;           /* (every commit's since it was made: modui_cost) */
    int snap_mod;             /* (the snapshot being built: its index in mods; -1 not in it) */
    ModUiImages images;       /* the image files its tree shows (ui_images.h) */
};

static ModUi **uis;           /* every mod's UI, in no order (the snapshot takes modrt_running's) */
static ModUiCost snap_cost;   /* the snapshots' builds (modui_frame_end) */
static int nuis, capuis;
static uint32_t next_serial;
static uint64_t mount_order, open_serial;
static int dirty;             /* something changed since the last snapshot */
static int game_hud_hidden;   /* the game hides its own HUD (modrt_game_hud_shown), as the last snapshot was built with */

static uint32_t hash_of(uint32_t id) { return (id * 2654435761u) & (HASH_SIZE - 1); }

static int32_t find(const ModUi *u, uint32_t id) {
    if (!id) return -1;
    for (uint32_t h = hash_of(id);; h = (h + 1) & (HASH_SIZE - 1)) {
        if (!u->hkeys[h]) return -1;
        if (u->hkeys[h] == id) return u->hvals[h];
    }
}
static void hash_put(ModUi *u, uint32_t id, int32_t slot) {
    uint32_t h = hash_of(id);
    while (u->hkeys[h] && u->hkeys[h] != id) h = (h + 1) & (HASH_SIZE - 1);
    u->hkeys[h] = id, u->hvals[h] = slot;
}
static void hash_del(ModUi *u, uint32_t id) {
    uint32_t h = hash_of(id);
    while (u->hkeys[h] != id) {
        if (!u->hkeys[h]) return;
        h = (h + 1) & (HASH_SIZE - 1);
    }
    /* (backward-shift deletion: the entries after it that would no longer be found move up) */
    for (uint32_t j = (h + 1) & (HASH_SIZE - 1);; j = (j + 1) & (HASH_SIZE - 1)) {
        if (!u->hkeys[j]) break;
        const uint32_t home = hash_of(u->hkeys[j]);
        if (((j - home) & (HASH_SIZE - 1)) >= ((j - h) & (HASH_SIZE - 1))) {
            u->hkeys[h] = u->hkeys[j], u->hvals[h] = u->hvals[j];
            h = j;
        }
    }
    u->hkeys[h] = 0;
}

static void props_free(UiProps *p) {
    if (!p) return;
    modui_image_drop(p->image);
    for (int i = 0; i < S_COUNT; i++) free(p->s[i]);
    for (int i = 0; i < p->noptions; i++) free(p->options[i]);
    free(p->options);
    free(p);
}

static UiProps *props_copy(const UiProps *p) {
    UiProps *c = (UiProps *)calloc(1, sizeof *c);
    if (!c) return NULL;
    if (!p) return c;
    *c = *p;
    memset(c->s, 0, sizeof c->s);
    c->options = NULL, c->noptions = 0;
    modui_image_hold(c->image);   /* (a reference of its own: props_free drops it) */
    for (int i = 0; i < S_COUNT; i++)
        if (p->s[i] && !(c->s[i] = (char *)malloc(p->slen[i] + 1))) return props_free(c), NULL;
        else if (p->s[i]) memcpy(c->s[i], p->s[i], p->slen[i] + 1);
    if (p->noptions) {
        if (!(c->options = (char **)calloc((size_t)p->noptions, sizeof *c->options))) return props_free(c), NULL;
        for (int i = 0; i < p->noptions; i++, c->noptions++)
            if (!(c->options[i] = strdup(p->options[i]))) return props_free(c), NULL;
    }
    return c;
}

/* What a node's props count against MODUI_PROPS_BYTES: their strings' bytes, and 16 for each prop given */
static size_t props_bytes(const UiProps *p) {
    size_t n = 0;
    for (int i = 0; i < S_COUNT; i++) n += p->s[i] ? p->slen[i] : 0;
    for (int i = 0; i < p->noptions; i++) n += strlen(p->options[i]) + 1;
    for (uint64_t h = p->has; h; h &= h - 1) n += 16;
    return n;
}

static void draw_let_go(struct UiDraw *d);

static void node_free_contents(UiNode *n) {
    props_free(n->props);
    free(n->text);
    free(n->slot);
    draw_let_go(n->draw);
    n->props = NULL, n->text = NULL, n->slot = NULL, n->draw = NULL;
}

static void mount_free(UiMount *mt) {
    free(mt->key), free(mt->title), free(mt->owner), free(mt->slot);
    memset(mt, 0, sizeof *mt);
    mt->node = -1;
}

static void slot_release(ModUi *u, int32_t i) {
    UiNode *n = &u->nodes[i];
    if (n->slot && !n->dead) u->nslots--;   /* (a removed one's slot left the count when it was removed: remove_node) */
    node_free_contents(n);
    n->id = 0;
    n->next = u->free_head;
    u->free_head = i;
}

static ModUi *ui_new(ModRt *m) {
    if (nuis == capuis) {
        const int cap = capuis ? capuis * 2 : 8;
        ModUi **grown = (ModUi **)realloc(uis, sizeof *grown * (size_t)cap);
        if (!grown) return NULL;
        uis = grown, capuis = cap;
    }
    ModUi *u = (ModUi *)calloc(1, sizeof *u);
    if (!u || !(u->hkeys = (uint32_t *)calloc(HASH_SIZE, sizeof *u->hkeys)) ||
        !(u->hvals = (int32_t *)calloc(HASH_SIZE, sizeof *u->hvals))) {
        if (u) free(u->hkeys), free(u->hvals);
        free(u);
        return NULL;
    }
    u->m = m;
    u->images.root = m->root, u->images.mod_id = m->id;
    u->serial = ++next_serial;
    u->free_head = -1;
    u->snap_mod = -1;
    u->js_events = u->js_flush = JS_UNDEFINED;
    for (int i = 0; i < MOUNTS; i++) u->mounts[i].node = -1;
    uis[nuis++] = u;
    m->ui = u;
    return u;
}

static void ui_free(ModUi *u) {
    for (int32_t i = 0; i < u->nnodes; i++)
        if (u->nodes[i].id) node_free_contents(&u->nodes[i]);
    modui_images_gone(&u->images);   /* (none is left by now; a snapshot may still hold some, which outlive the mod) */
    for (int i = 0; i < MOUNTS; i++) mount_free(&u->mounts[i]);
    free(u->nodes);
    free(u->hkeys);
    free(u->hvals);
    free(u);
}

/* ---- refusals ---- */

typedef struct {
    ModUi *u;
    char *why;
    size_t cap;
    int op;                   /* the op being applied (0-based), for the message */
    const char *opname;
    /* the undo journal */
    struct Undo *undo;
    int nundo, capundo;
    int linked;               /* an op linked a node somewhere: the depth is checked before the batch is kept */
    int drew;                 /* an op gave a canvas a draw list: the mod's commands are counted before it is kept */
} Batch;

static int refuse(Batch *b, const char *fmt, ...) {
    char msg[256];
    va_list a;
    va_start(a, fmt);
    vsnprintf(msg, sizeof msg, fmt, a);
    va_end(a);
    if (b->op >= 0) snprintf(b->why, b->cap, "op %d (%s): %s", b->op, b->opname ? b->opname : "?", msg);
    else snprintf(b->why, b->cap, "%s", msg);
    return 0;
}

/* ---- props ---- */

static int is_int(const ModJson *v, double lo, double hi) {
    return v->type == MOD_JSON_NUMBER && v->num == floor(v->num) && v->num >= lo && v->num <= hi;
}

static int enum_of(const ModJson *v, const char *const *names) {
    if (v->type != MOD_JSON_STRING) return -1;
    for (int i = 0; names[i]; i++)
        if (!strcmp(v->str, names[i])) return i;
    return -1;
}

static int set_str(UiProps *p, int s, const char *text, size_t len) {
    char *c = (char *)malloc(len + 1);
    if (!c) return 0;
    memcpy(c, text, len);
    c[len] = 0;
    free(p->s[s]);
    p->s[s] = c, p->slen[s] = (uint32_t)len;
    return 1;
}

static void clear_prop(UiProps *p, int k) {
    MkwVkUiNode *n = &p->n;
    const Prop *d = &props_table[k];
    p->has &= ~((uint64_t)1 << k);
    if (k == P_SRC) modui_image_drop(p->image), p->image = NULL;
    if (k == P_NAME) n->icon = 0;
    if (d->str >= 0 && k != P_VALUE) {
        free(p->s[d->str]), p->s[d->str] = NULL, p->slen[d->str] = 0;
        return;
    }
    switch (k) {
    case P_WIDTH: n->width = 0, n->flags &= ~(uint32_t)MKWVK_UI_FLAG_HAS_WIDTH; break;
    case P_HEIGHT: n->height = 0, n->flags &= ~(uint32_t)MKWVK_UI_FLAG_HAS_HEIGHT; break;
    case P_GROW: n->grow = 0; break;
    case P_GAP: n->gap = 0, n->flags &= ~(uint32_t)MKWVK_UI_FLAG_HAS_GAP; break;
    case P_PADDING: memset(n->padding, 0, sizeof n->padding), n->flags &= ~(uint32_t)MKWVK_UI_FLAG_HAS_PADDING; break;
    case P_ALIGN: n->align = MKWVK_UI_ALIGN_DEFAULT; break;
    case P_JUSTIFY: n->justify = MKWVK_UI_JUSTIFY_START; break;
    case P_WRAP: n->flags &= ~(uint32_t)(MKWVK_UI_FLAG_WRAP | MKWVK_UI_FLAG_HAS_WRAP); break;
    case P_COLUMNS: n->columns = 0; break;
    case P_COLOR: n->color = MKWVK_UI_COLOR_DEFAULT, n->rgb = 0; break;
    case P_SIZE: n->size = 0; break;
    case P_WEIGHT: n->flags &= ~(uint32_t)MKWVK_UI_FLAG_BOLD; break;
    case P_OUTLINE: n->flags &= ~(uint32_t)MKWVK_UI_FLAG_OUTLINE; break;
    case P_FOLLOW: n->flags &= ~(uint32_t)MKWVK_UI_FLAG_FOLLOW_END; break;
    case P_VALUE:
        n->value = 0;
        free(p->s[S_VALUE]), p->s[S_VALUE] = NULL, p->slen[S_VALUE] = 0;
        break;
    case P_MIN: n->min = 0; break;
    case P_MAX: n->max = 0; break;
    case P_STEP: n->step = 0; break;
    case P_OPTIONS:
        for (int i = 0; i < p->noptions; i++) free(p->options[i]);
        free(p->options), p->options = NULL, p->noptions = 0;
        break;
    case P_SELECTED: n->selected = 0, n->flags &= ~(uint32_t)MKWVK_UI_FLAG_HAS_SELECTED; break;
    case P_MAX_LENGTH: n->max_length = 0; break;
    case P_DISABLED: n->flags &= ~(uint32_t)MKWVK_UI_FLAG_DISABLED; break;
    case P_AUTO_FOCUS: n->flags &= ~(uint32_t)MKWVK_UI_FLAG_AUTOFOCUS; break;
    case P_ACTION: n->prompt = 0; break;
    case P_REGION: p->region = 0; break;
    case P_ANCHOR: p->anchor = 0; break;
    case P_MARGIN: p->margin = 0; break;
    case P_AT: memset(&p->at, 0, sizeof p->at); break;
    case P_OFFSET: memset(p->offset, 0, sizeof p->offset); break;
    case P_MAX_DISTANCE: p->max_distance = 0; break;
    case P_FADE: p->fade = 0; break;
    case P_OCCLUDE: p->occlude = 0; break;
    case P_BILLBOARD: p->billboard = 0; break;
    case P_METRES: p->metres = 0; break;
    case P_X: p->x = 0; break;
    case P_Y: p->y = 0; break;
    case P_RESIZABLE: p->resizable = 0; break;
    case P_FULLSCREEN: p->fullscreen = 0; break;
    case P_TEXT_ALIGN: n->text_align = MKWVK_UI_ALIGN_DEFAULT; break;
    case P_FIT: n->fit = MKWVK_UI_FIT_CONTAIN; break;
    case P_TINT: n->color = MKWVK_UI_COLOR_DEFAULT, n->rgb = 0; break;
    default:
        if (d->kind == K_EVENT) n->events &= ~(uint32_t)d->lo;
        break;
    }
}

#define WORLD_FAR_ORIGIN 1e6   /* metres from the world's origin a World point may be (the actors' positions' own bound) */

/* {x, y, z}, each a number from lo to hi: 1 with it in out */
static int vec_of(const ModJson *v, double lo, double hi, double out[3]) {
    if (v->type != MOD_JSON_OBJECT) return 0;
    int got = 0;
    for (const ModJson *c = v->child; c; c = c->next) {
        const int k = !strcmp(c->key, "x") ? 0 : !strcmp(c->key, "y") ? 1 : !strcmp(c->key, "z") ? 2 : -1;
        if (k < 0 || (got >> k & 1) || c->type != MOD_JSON_NUMBER || !(c->num >= lo && c->num <= hi)) return 0;
        out[k] = c->num, got |= 1 << k;
    }
    return got == 7;
}

/* A World's at: {x, y, z} or {actor: {id, generation}} (an Actor handle's, as the reconciler sends it) */
static int at_of(const ModJson *v, WorldAt *out) {
    WorldAt a;
    memset(&a, 0, sizeof a);
    if (v->type != MOD_JSON_OBJECT) return 0;
    if (v->child && !v->child->next && !strcmp(v->child->key, "actor")) {
        const ModJson *h = v->child;
        int got = 0;
        if (h->type != MOD_JSON_OBJECT) return 0;
        for (const ModJson *c = h->child; c; c = c->next) {
            const int k = !strcmp(c->key, "id") ? 0 : !strcmp(c->key, "generation") ? 1 : -1;
            if (k < 0 || (got >> k & 1) || !is_int(c, k ? 0 : 1, 4294967295.0)) return 0;
            if (k) a.gen = (uint32_t)c->num;
            else a.id = (uint32_t)c->num;
            got |= 1 << k;
        }
        if (got != 3) return 0;
        a.kind = AT_ACTOR;
    } else {
        if (!vec_of(v, -WORLD_FAR_ORIGIN, WORLD_FAR_ORIGIN, a.p)) return 0;
        a.kind = AT_POINT;
    }
    *out = a;
    return 1;
}

/* One prop of an element of type t set from its JSON value (null: taken off). 1, or 0 with the refusal said */
static int apply_prop(Batch *b, UiProps *p, int t, const char *name, const ModJson *v) {
    int k = 0;
    while (k < P_COUNT && strcmp(props_table[k].name, name)) k++;
    if (k == P_COUNT) return refuse(b, "%s has no prop \"%.40s\" (docs/modding/ui-channel.md lists each element's)", type_names[t], name);
    const Prop *d = &props_table[k];
    if (!(d->elems & (1u << t))) return refuse(b, "%s takes no \"%s\"", type_names[t], d->name);
    if (v->type == MOD_JSON_NULL) {
        clear_prop(p, k);
        return 1;
    }
    MkwVkUiNode *n = &p->n;
    switch (d->kind) {
    case K_NUM:
        if (v->type != MOD_JSON_NUMBER || v->num < d->lo || v->num > d->hi)
            return refuse(b, "%s's \"%s\" is a number from %g to %g", type_names[t], d->name, d->lo, d->hi);
        switch (k) {
        case P_WIDTH: n->width = (float)v->num, n->flags |= MKWVK_UI_FLAG_HAS_WIDTH; break;
        case P_HEIGHT: n->height = (float)v->num, n->flags |= MKWVK_UI_FLAG_HAS_HEIGHT; break;
        case P_GAP: n->gap = (float)v->num, n->flags |= MKWVK_UI_FLAG_HAS_GAP; break;
        case P_MIN: n->min = v->num; break;
        case P_MAX: n->max = v->num; break;
        case P_STEP: n->step = v->num; break;
        case P_MARGIN: p->margin = (float)v->num; break;
        case P_MAX_DISTANCE: p->max_distance = (float)v->num; break;
        case P_FADE: p->fade = (float)v->num; break;
        case P_METRES: p->metres = (float)v->num; break;
        case P_X: p->x = (float)v->num; break;
        case P_Y: p->y = (float)v->num; break;
        }
        break;
    case K_AT:
        if (!at_of(v, &p->at))
            return refuse(b, "World's \"at\" is a point {x, y, z} (metres, each within %g of the origin) or an actor "
                          "{actor: {id, generation}} (its handle's)", WORLD_FAR_ORIGIN);
        break;
    case K_VEC:
        if (!vec_of(v, d->lo, d->hi, p->offset))
            return refuse(b, "World's \"offset\" is {x, y, z}, metres, each from %g to %g", d->lo, d->hi);
        break;
    case K_INT:
        if (!is_int(v, d->lo, d->hi))
            return refuse(b, "%s's \"%s\" is a whole number from %g to %g", type_names[t], d->name, d->lo, d->hi);
        if (k == P_COLUMNS) n->columns = (int32_t)v->num;
        else if (k == P_SELECTED) n->selected = (int32_t)v->num, n->flags |= MKWVK_UI_FLAG_HAS_SELECTED;
        else if (k == P_MAX_LENGTH) n->max_length = (int32_t)v->num;
        break;
    case K_BOOL:
    case K_EVENT: {
        if (v->type != MOD_JSON_TRUE && v->type != MOD_JSON_FALSE)
            return refuse(b, "%s's \"%s\" is true or false%s", type_names[t], d->name,
                          d->kind == K_EVENT ? " (the reconciler sends true for a handler it holds; never a function)" : "");
        const int on = v->type == MOD_JSON_TRUE;
        uint32_t bit = 0;
        switch (k) {
        case P_WRAP: bit = MKWVK_UI_FLAG_WRAP, n->flags |= MKWVK_UI_FLAG_HAS_WRAP; break;
        case P_OUTLINE: bit = MKWVK_UI_FLAG_OUTLINE; break;
        case P_DISABLED: bit = MKWVK_UI_FLAG_DISABLED; break;
        case P_AUTO_FOCUS: bit = MKWVK_UI_FLAG_AUTOFOCUS; break;
        case P_BILLBOARD: p->billboard = (uint8_t)on; break;
        case P_RESIZABLE: p->resizable = (uint8_t)on; break;
        case P_FULLSCREEN: p->fullscreen = (uint8_t)on; break;
        }
        if (d->kind == K_EVENT) n->events = on ? n->events | (uint32_t)d->lo : n->events & ~(uint32_t)d->lo;
        else n->flags = on ? n->flags | bit : n->flags & ~bit;
        break;
    }
    case K_STR:
        if (v->type != MOD_JSON_STRING || strlen(v->str) > (size_t)d->hi || strlen(v->str) < (size_t)d->lo)
            return refuse(b, "%s's \"%s\" is text of %g to %g bytes", type_names[t], d->name, d->lo, d->hi);
        if (d->str == S_ID && !name_ok(v->str))   /* (a window's id is its key, as mount's opts.id is: the same names) */
            return refuse(b, "%s's \"id\" is 1 to 64 of a-z, A-Z, 0-9, '.', '_', ':' and '-'", type_names[t]);
        if (!set_str(p, d->str, v->str, strlen(v->str))) return refuse(b, "out of memory");
        if (k == P_SRC) {   /* (the mod's image of that file: shared with its other nodes that show it, decoded once) */
            char why[200];
            ModUiImage *img = modui_image_get(&b->u->images, v->str, why, sizeof why);
            if (!img) return refuse(b, "Image's \"src\": %s", why);
            modui_image_drop(p->image);
            p->image = img;
        }
        break;
    case K_ICON: {
        const int e = v->type == MOD_JSON_STRING ? enum_of(v, d->names) : -1;
        if (e < 0)
            return refuse(b, "Icon's \"name\" is one of the built-in icons (\"heart\", \"rupee\", \"star\"...: "
                          "docs/modding/ui.md lists them), not \"%.40s\"", v->type == MOD_JSON_STRING ? v->str : "?");
        if (!set_str(p, d->str, v->str, strlen(v->str))) return refuse(b, "out of memory");
        n->icon = (uint8_t)e;
        break;
    }
    case K_ENUM: {
        if (k == P_OCCLUDE && (v->type == MOD_JSON_TRUE || v->type == MOD_JSON_FALSE)) {   /* (occlude, occlude={false}) */
            p->occlude = v->type == MOD_JSON_TRUE ? MKWVK_UI_OCCLUDE_HIDE : MKWVK_UI_OCCLUDE_NONE;
            break;
        }
        const int e = enum_of(v, d->names);
        if (e < 0) {
            char list[160] = "";
            size_t o = 0;
            for (int i = 0; d->names[i] && o < sizeof list; i++)
                o += (size_t)snprintf(list + o, sizeof list - o, "%s\"%s\"", i ? ", " : "", d->names[i]);
            return refuse(b, "%s's \"%s\" is one of %s", type_names[t], d->name, list);
        }
        switch (k) {
        case P_ALIGN: n->align = (uint8_t)(e + 1); break;
        case P_JUSTIFY: n->justify = (uint8_t)e; break;
        case P_WEIGHT: n->flags = e ? n->flags | MKWVK_UI_FLAG_BOLD : n->flags & ~(uint32_t)MKWVK_UI_FLAG_BOLD; break;
        case P_ACTION: n->prompt = (uint8_t)e; break;
        case P_REGION: p->region = (uint8_t)e; break;
        case P_ANCHOR: p->anchor = (uint8_t)(e + 1); break;
        case P_TEXT_ALIGN: n->text_align = (uint8_t)(e + 1); break;
        case P_OCCLUDE: p->occlude = (uint8_t)e; break;
        case P_FIT: n->fit = (uint8_t)e; break;
        case P_FOLLOW:
            n->flags = e ? n->flags | MKWVK_UI_FLAG_FOLLOW_END : n->flags & ~(uint32_t)MKWVK_UI_FLAG_FOLLOW_END;
            break;
        }
        break;
    }
    case K_COLOR: {
        static const char *const tokens[] = {"accent", "muted", "danger", "ink", NULL};
        const int e = enum_of(v, tokens);
        unsigned rgb = 0;
        int used = 0;
        if (e >= 0) n->color = (uint8_t)(MKWVK_UI_COLOR_ACCENT + e), n->rgb = 0;
        else if (v->type == MOD_JSON_STRING && strlen(v->str) == 7 && v->str[0] == '#' &&
                 sscanf(v->str + 1, "%6x%n", &rgb, &used) == 1 && used == 6)
            n->color = MKWVK_UI_COLOR_RGB, n->rgb = rgb;
        else
            return refuse(b, "%s's \"%s\" is \"accent\", \"muted\", \"danger\", \"ink\" or \"#rrggbb\" (style is tokens, "
                          "not CSS)", type_names[t], d->name);
        break;
    }
    case K_PAD: {
        float pad[4];
        if (v->type == MOD_JSON_NUMBER && v->num >= d->lo && v->num <= d->hi) {
            pad[0] = pad[1] = pad[2] = pad[3] = (float)v->num;
        } else if (v->type == MOD_JSON_ARRAY && (v->count == 2 || v->count == 4)) {
            float got[4];
            int i = 0;
            for (const ModJson *c = v->child; c; c = c->next, i++) {
                if (c->type != MOD_JSON_NUMBER || c->num < d->lo || c->num > d->hi) goto bad_pad;
                got[i] = (float)c->num;
            }
            if (v->count == 2) pad[0] = pad[2] = got[0], pad[1] = pad[3] = got[1];
            else memcpy(pad, got, sizeof pad);
        } else {
        bad_pad:
            return refuse(b, "%s's \"padding\" is a number, [vertical, horizontal] or [top, right, bottom, left], each 0 to "
                          "512", type_names[t]);
        }
        memcpy(n->padding, pad, sizeof pad);
        n->flags |= MKWVK_UI_FLAG_HAS_PADDING;
        break;
    }
    case K_GROW:
        if (v->type == MOD_JSON_TRUE || v->type == MOD_JSON_FALSE) n->grow = v->type == MOD_JSON_TRUE ? 1.0f : 0.0f;
        else if (v->type == MOD_JSON_NUMBER && v->num >= d->lo && v->num <= d->hi) n->grow = (float)v->num;
        else return refuse(b, "%s's \"grow\" is true, false or a number from 0 to 64", type_names[t]);
        break;
    case K_SIZE:
        if (t == MKWVK_UI_SPACER) {
            if (v->type != MOD_JSON_NUMBER || v->num < 0 || v->num > d->hi)
                return refuse(b, "Spacer's \"size\" is a number from 0 to 4096 (its length)");
            n->size = (float)v->num;
        } else {
            static const char *const tokens[] = {"small", "body", "large", "title", NULL};
            static const float px[] = {TEXT_SIZE_SMALL, TEXT_SIZE_BODY, TEXT_SIZE_LARGE, TEXT_SIZE_TITLE};
            const int e = enum_of(v, tokens);
            if (e >= 0) n->size = px[e];
            else if (v->type == MOD_JSON_NUMBER && v->num >= 8 && v->num <= 96) n->size = (float)v->num;
            else return refuse(b, "%s's \"size\" is \"small\", \"body\", \"large\", \"title\" or a number from 8 to 96",
                               type_names[t]);
        }
        break;
    case K_OPTIONS: {
        if (v->type != MOD_JSON_ARRAY || v->count > OPTIONS_MAX)
            return refuse(b, "Choice's \"options\" is an array of at most %d texts", OPTIONS_MAX);
        for (const ModJson *c = v->child; c; c = c->next)
            if (c->type != MOD_JSON_STRING || strlen(c->str) > OPTION_BYTES)
                return refuse(b, "Choice's \"options\" are texts of at most %d bytes", OPTION_BYTES);
        clear_prop(p, P_OPTIONS);
        if (v->count && !(p->options = (char **)calloc((size_t)v->count, sizeof *p->options))) return refuse(b, "out of memory");
        for (const ModJson *c = v->child; c; c = c->next, p->noptions++)
            if (!(p->options[p->noptions] = strdup(c->str))) return refuse(b, "out of memory");
        break;
    }
    case K_VALUE:
        switch (t) {
        case MKWVK_UI_TOGGLE:
            if (v->type != MOD_JSON_TRUE && v->type != MOD_JSON_FALSE) return refuse(b, "Toggle's \"value\" is true or false");
            n->value = v->type == MOD_JSON_TRUE;
            break;
        case MKWVK_UI_CHOICE:
            if (!is_int(v, 0, OPTIONS_MAX - 1)) return refuse(b, "Choice's \"value\" is an option's index, 0 to %d", OPTIONS_MAX - 1);
            n->value = v->num;
            break;
        case MKWVK_UI_SLIDER:
        case MKWVK_UI_PROGRESS:
            if (v->type != MOD_JSON_NUMBER || v->num < d->lo || v->num > d->hi)
                return refuse(b, "%s's \"value\" is a number", type_names[t]);
            n->value = v->num;
            break;
        default: {   /* TextInput, Keybind: text */
            const size_t most = t == MKWVK_UI_TEXT_INPUT ? MODUI_TEXT_BYTES : 32;
            if (v->type != MOD_JSON_STRING || strlen(v->str) > most)
                return refuse(b, "%s's \"value\" is text of at most %zu bytes", type_names[t], most);
            if (!set_str(p, S_VALUE, v->str, strlen(v->str))) return refuse(b, "out of memory");
            break;
        }
        }
        break;
    }
    p->has |= (uint64_t)1 << k;
    return 1;
}

/* The props of an element from a JSON object, over base (a copy: base is left as it is). NULL with the refusal said */
static UiProps *props_from(Batch *b, int t, const UiProps *base, const ModJson *obj) {
    if (obj && obj->type != MOD_JSON_OBJECT && obj->type != MOD_JSON_NULL)
        return refuse(b, "props are an object of plain values"), NULL;
    UiProps *p = props_copy(base);
    if (!p) return refuse(b, "out of memory"), NULL;
    if (obj && obj->type == MOD_JSON_OBJECT)
        for (const ModJson *v = obj->child; v; v = v->next)
            if (!apply_prop(b, p, t, v->key, v)) return props_free(p), NULL;
    const size_t bytes = props_bytes(p);
    if (bytes > MODUI_PROPS_BYTES) {
        props_free(p);
        return refuse(b, "its props come to %zu bytes, over the %d a node may have", bytes, MODUI_PROPS_BYTES), NULL;
    }
    return p;
}

/* ---- the journal ---- */

enum { U_CREATE, U_PROPS, U_TEXT, U_LINK, U_REMOVE, U_MOUNT, U_SLOT, U_DRAW };
typedef struct Undo {
    int kind;
    int32_t node;
    int32_t parent, before;   /* U_LINK: where it was (parent -1: nowhere), before the sibling it was before (-1: last) */
    void *ptr;                /* U_PROPS, U_TEXT, U_SLOT, U_DRAW: what it had */
    uint32_t len;
    int count;                /* U_REMOVE: the nodes it took off the live count */
    int mount;                /* U_MOUNT: the mount's index */
    UiMount was;              /* U_MOUNT: the mount as it was */
    int32_t node_mount;       /* U_MOUNT: the node's mount field before */
} Undo;

static int journal(Batch *b, const Undo *e) {
    if (b->nundo == b->capundo) {
        const int cap = b->capundo ? b->capundo * 2 : 64;
        Undo *grown = (Undo *)realloc(b->undo, sizeof *grown * (size_t)cap);
        if (!grown) return refuse(b, "out of memory");
        b->undo = grown, b->capundo = cap;
    }
    b->undo[b->nundo++] = *e;
    return 1;
}

static void unlink_node(ModUi *u, int32_t i) {
    UiNode *n = &u->nodes[i];
    if (n->parent < 0) return;
    UiNode *p = &u->nodes[n->parent];
    if (n->prev >= 0) u->nodes[n->prev].next = n->next;
    else p->first = n->next;
    if (n->next >= 0) u->nodes[n->next].prev = n->prev;
    else p->last = n->prev;
    n->parent = n->prev = n->next = -1;
}

/* i made a child of parent, before `before` (-1: last) */
static void link_node(ModUi *u, int32_t i, int32_t parent, int32_t before) {
    UiNode *n = &u->nodes[i], *p = &u->nodes[parent];
    n->parent = parent;
    n->next = before;
    n->prev = before >= 0 ? u->nodes[before].prev : p->last;
    if (n->prev >= 0) u->nodes[n->prev].next = i;
    else p->first = i;
    if (before >= 0) u->nodes[before].prev = i;
    else p->last = i;
}

/* Each node of i's subtree marked dead (or alive again); their count */
static int mark_subtree(ModUi *u, int32_t i, int dead) {
    int count = 0;
    for (int32_t c = i;;) {
        u->nodes[c].dead = (uint8_t)dead;
        count++;
        if (u->nodes[c].first >= 0) {
            c = u->nodes[c].first;
            continue;
        }
        while (c != i && u->nodes[c].next < 0) c = u->nodes[c].parent;
        if (c == i) break;
        c = u->nodes[c].next;
    }
    return count;
}

static void free_subtree(ModUi *u, int32_t i) {
    /* (post-order without recursion: a child freed before its parent; the parent's links are read before) */
    int32_t c = i;
    for (;;) {
        while (u->nodes[c].first >= 0) c = u->nodes[c].first;
        const int32_t parent = u->nodes[c].parent, next = u->nodes[c].next;
        if (c == i) {
            hash_del(u, u->nodes[c].id);
            slot_release(u, c);
            return;
        }
        u->nodes[parent].first = next;   /* (taken off its parent: the parent ends up a leaf, freed in its turn) */
        if (next >= 0) u->nodes[next].prev = -1;
        hash_del(u, u->nodes[c].id);
        slot_release(u, c);
        c = next >= 0 ? next : parent;
    }
}

static void rollback(Batch *b) {
    ModUi *u = b->u;
    for (int k = b->nundo - 1; k >= 0; k--) {
        Undo *e = &b->undo[k];
        UiNode *n = &u->nodes[e->node >= 0 ? e->node : 0];
        switch (e->kind) {
        case U_CREATE:
            hash_del(u, n->id);
            slot_release(u, e->node);
            u->live--;
            break;
        case U_PROPS:
            props_free(n->props);
            n->props = (UiProps *)e->ptr;
            break;
        case U_TEXT:
            free(n->text);
            n->text = (char *)e->ptr, n->text_len = e->len;
            break;
        case U_DRAW:
            draw_let_go(n->draw);
            n->draw = (struct UiDraw *)e->ptr;
            break;
        case U_SLOT:
            if (n->slot && !e->ptr) u->nslots--;
            if (!n->slot && e->ptr) u->nslots++;
            free(n->slot);
            n->slot = (char *)e->ptr;
            break;
        case U_LINK:
            unlink_node(u, e->node);
            if (e->parent >= 0) link_node(u, e->node, e->parent, e->before);
            break;
        case U_REMOVE:
            mark_subtree(u, e->node, 0);
            u->live += e->count;
            u->nslots += (int)e->len;   /* (its slots count again) */
            break;
        case U_MOUNT: {
            UiMount *mt = &u->mounts[e->mount];
            free(mt->key), free(mt->title), free(mt->owner), free(mt->slot);
            *mt = e->was;
            u->nodes[e->node].mount = e->node_mount;
            break;
        }
        }
    }
    b->nundo = 0;
}

static void keep(Batch *b) {
    ModUi *u = b->u;
    for (int k = 0; k < b->nundo; k++) {
        Undo *e = &b->undo[k];
        switch (e->kind) {
        case U_PROPS: props_free((UiProps *)e->ptr); break;
        case U_TEXT:
        case U_SLOT: free(e->ptr); break;
        case U_DRAW: draw_let_go((struct UiDraw *)e->ptr); break;
        case U_MOUNT: free(e->was.key), free(e->was.title), free(e->was.owner), free(e->was.slot); break;
        case U_REMOVE: free_subtree(u, e->node); break;
        }
    }
    b->nundo = 0;
}

/* ---- the ops ---- */

static int32_t take_slot(ModUi *u) {
    if (u->free_head >= 0) {
        const int32_t i = u->free_head;
        u->free_head = u->nodes[i].next;
        return i;
    }
    if (u->nnodes == u->capnodes) {
        const int32_t cap = u->capnodes ? u->capnodes * 2 : 64;
        UiNode *grown = (UiNode *)realloc(u->nodes, sizeof *grown * (size_t)cap);
        if (!grown) return -1;
        u->nodes = grown, u->capnodes = cap;
    }
    return u->nnodes++;
}

static int id_arg(Batch *b, const ModJson *v, const char *what, uint32_t *out) {
    if (!v || !is_int(v, 1, 2147483647.0)) return refuse(b, "%s is a node id, a whole number from 1 to 2^31 - 1", what);
    *out = (uint32_t)v->num;
    return 1;
}

/* A live node of the mod's by id: its slot, or -1 with the refusal said */
static int32_t node_arg(Batch *b, const ModJson *v, const char *what) {
    uint32_t id;
    if (!id_arg(b, v, what, &id)) return -1;
    const int32_t i = find(b->u, id);
    if (i < 0 || b->u->nodes[i].dead) {
        refuse(b, "%s %u is no node of the mod's%s", what, id, i >= 0 ? " (removed by this batch)" : "");
        return -1;
    }
    return i;
}

static int op_create(Batch *b, const ModJson *const *a, int n) {
    ModUi *u = b->u;
    uint32_t id;
    if (n != 4) return refuse(b, "[\"create\", id, type, props]");
    if (!id_arg(b, a[1], "its id", &id)) return 0;
    const int32_t was = find(u, id);
    if (was >= 0) return refuse(b, "node %u %s", id, u->nodes[was].dead ? "was removed by this batch: an id is used again only "
                                "after the commit that removed it" : "already exists");
    if (a[2]->type != MOD_JSON_STRING) return refuse(b, "its type is an element's name");
    int t = 1;
    while (t < MKWVK_UI_TYPE_COUNT && strcmp(type_names[t], a[2]->str)) t++;
    if (t == MKWVK_UI_TYPE_COUNT) return refuse(b, "\"%.40s\" is not an element (docs/modding/ui-channel.md lists them)", a[2]->str);
    if (u->live >= MODUI_NODES) return refuse(b, "a mod may have %d nodes", MODUI_NODES);
    UiProps *p = props_from(b, t, NULL, a[3]);
    if (!p) return 0;
    const int32_t i = take_slot(u);
    if (i < 0) return props_free(p), refuse(b, "out of memory");
    UiNode *nd = &u->nodes[i];
    memset(nd, 0, sizeof *nd);
    nd->id = id, nd->type = (uint8_t)t, nd->props = p;
    nd->parent = nd->first = nd->last = nd->prev = nd->next = nd->mount = -1;
    hash_put(u, id, i);
    u->live++;
    const Undo e = {U_CREATE, i, -1, -1, NULL, 0, 0, 0, {0}, 0};
    if (!journal(b, &e)) {
        hash_del(u, id), slot_release(u, i), u->live--;
        return 0;
    }
    return 1;
}

static int op_set(Batch *b, const ModJson *const *a, int n) {
    if (n != 3) return refuse(b, "[\"set\", id, props]");
    const int32_t i = node_arg(b, a[1], "its id");
    if (i < 0) return 0;
    UiNode *nd = &b->u->nodes[i];
    if (a[2]->type != MOD_JSON_OBJECT) return refuse(b, "props are an object of plain values");
    UiProps *p = props_from(b, nd->type, nd->props, a[2]);
    if (!p) return 0;
    const Undo e = {U_PROPS, i, -1, -1, nd->props, 0, 0, 0, {0}, 0};
    if (!journal(b, &e)) return props_free(p), 0;
    nd->props = p;
    return 1;
}

static int op_text(Batch *b, const ModJson *const *a, int n) {
    if (n != 3) return refuse(b, "[\"text\", id, string]");
    const int32_t i = node_arg(b, a[1], "its id");
    if (i < 0) return 0;
    UiNode *nd = &b->u->nodes[i];
    if (nd->type != MKWVK_UI_TEXT) return refuse(b, "node %u is a %s: only a Text has text", nd->id, type_names[nd->type]);
    if (a[2]->type != MOD_JSON_STRING) return refuse(b, "a Text's text is a string");
    const size_t len = strlen(a[2]->str);
    if (len > MODUI_TEXT_BYTES) return refuse(b, "a Text's text is at most %d bytes (it has %zu)", MODUI_TEXT_BYTES, len);
    char *t = (char *)malloc(len + 1);
    if (!t) return refuse(b, "out of memory");
    memcpy(t, a[2]->str, len + 1);
    const Undo e = {U_TEXT, i, -1, -1, nd->text, nd->text_len, 0, 0, {0}, 0};
    if (!journal(b, &e)) return free(t), 0;
    nd->text = t, nd->text_len = (uint32_t)len;
    return 1;
}

/* Whether a child of type c may go into a parent of type p (1), or why not */
static const char *fits(int p, int c) {
    if (!(E_PARENTS & (1u << p))) return "takes no children";
    if (E_SURFACES & (1u << c))
        return "cannot hold a surface (Hud, Window, SettingsPage, DebugPage and World are mounted, not inserted)";
    if (p == MKWVK_UI_TABS && c != MKWVK_UI_TAB) return "holds only Tab";
    if (c == MKWVK_UI_TAB && p != MKWVK_UI_TABS) return "cannot hold a Tab (a Tab goes in Tabs)";
    return NULL;
}

static int op_insert(Batch *b, const ModJson *const *a, int n) {
    ModUi *u = b->u;
    if (n != 4) return refuse(b, "[\"insert\", parentId, id, beforeId or 0]");
    const int32_t parent = node_arg(b, a[1], "its parent");
    if (parent < 0) return 0;
    const int32_t i = node_arg(b, a[2], "its node");
    if (i < 0) return 0;
    int32_t before = -1;
    if (!(a[3]->type == MOD_JSON_NUMBER && a[3]->num == 0) && (before = node_arg(b, a[3], "before")) < 0) return 0;
    UiNode *nd = &u->nodes[i];
    const char *no = fits(u->nodes[parent].type, nd->type);
    if (no) return refuse(b, "a %s %s", type_names[u->nodes[parent].type], no);
    if (nd->mount >= 0) return refuse(b, "node %u is mounted: unmount it before it goes into a tree", nd->id);
    if (before >= 0 && (u->nodes[before].parent != parent || before == i))
        return refuse(b, "node %u is not a child of node %u", u->nodes[before].id, u->nodes[parent].id);
    for (int32_t p = parent, steps = 0; p >= 0; p = u->nodes[p].parent)
        if (p == i || ++steps > 2 * MODUI_NODES) return refuse(b, "node %u would be inside itself", nd->id);
    const Undo e = {U_LINK, i, nd->parent, nd->parent >= 0 ? nd->next : -1, NULL, 0, 0, 0, {0}, 0};
    if (!journal(b, &e)) return 0;
    unlink_node(u, i);
    link_node(u, i, parent, before);
    b->linked = 1;
    return 1;
}

static int unmount(Batch *b, int32_t i);

static int remove_node(Batch *b, int32_t i);

/* the slots i and the nodes below it declare (mark_subtree's walk) */
static int slots_in_subtree(const ModUi *u, int32_t i) {
    int n = 0;
    for (int32_t c = i;;) {
        n += u->nodes[c].slot != NULL;
        if (u->nodes[c].first >= 0) {
            c = u->nodes[c].first;
            continue;
        }
        while (c != i && u->nodes[c].next < 0) c = u->nodes[c].parent;
        if (c == i) break;
        c = u->nodes[c].next;
    }
    return n;
}

static int op_remove(Batch *b, const ModJson *const *a, int n) {
    if (n != 2) return refuse(b, "[\"remove\", id]");
    const int32_t i = node_arg(b, a[1], "its id");
    if (i < 0) return 0;
    return remove_node(b, i);
}

/* ["reset"]: every node of the mod's removed, its mounts with them, as "remove" of each root would (journaled: a batch
   refused after it changes nothing). The reconciler starts a resync with it, so it never has to know which roots the host
   kept from a batch whose answer it did not see (its flush cut short after the commit: modapi/ui/runtime.js) */
static int op_reset(Batch *b, const ModJson *const *a, int n) {
    (void)a;
    if (n != 1) return refuse(b, "[\"reset\"]");
    ModUi *u = b->u;
    for (int32_t i = 0; i < u->nnodes; i++)
        if (u->nodes[i].id && !u->nodes[i].dead && u->nodes[i].parent < 0 && !remove_node(b, i)) return 0;
    return 1;
}

static int remove_node(Batch *b, int32_t i) {
    ModUi *u = b->u;
    UiNode *nd = &u->nodes[i];
    if (nd->mount >= 0 && !unmount(b, i)) return 0;
    const Undo link = {U_LINK, i, nd->parent, nd->parent >= 0 ? nd->next : -1, NULL, 0, 0, 0, {0}, 0};
    if (!journal(b, &link)) return 0;
    unlink_node(u, i);
    /* (the slots its subtree declares go when it is freed, once the batch is kept: until then they count, and their names
       are free for another node: op_slot looks at live nodes only) */
    const int count = mark_subtree(u, i, 1);
    /* (the slots it declares leave the count at once, so this batch may declare as many again; put back if it is refused) */
    const uint32_t slots = (uint32_t)slots_in_subtree(u, i);
    const Undo e = {U_REMOVE, i, -1, -1, NULL, slots, count, 0, {0}, 0};
    if (!journal(b, &e)) {
        mark_subtree(u, i, 0);
        return 0;
    }
    u->live -= count;
    u->nslots -= (int)slots;
    return 1;
}

static int journal_mount(Batch *b, int k, int32_t node) {
    UiMount *mt = &b->u->mounts[k];
    const Undo e = {U_MOUNT, node, -1, -1, NULL, 0, 0, k, *mt, b->u->nodes[node].mount};
    if (!journal(b, &e)) return 0;
    /* (the journal holds the old strings now; every caller then sets or clears the mount whole) */
    mt->key = mt->title = mt->owner = mt->slot = NULL;
    return 1;
}

static int unmount(Batch *b, int32_t i) {
    ModUi *u = b->u;
    const int k = u->nodes[i].mount;
    if (!journal_mount(b, k, i)) return 0;
    mount_free(&u->mounts[k]);
    u->nodes[i].mount = -1;
    dirty = 1;
    return 1;
}

static int op_unmount(Batch *b, const ModJson *const *a, int n) {
    if (n != 2) return refuse(b, "[\"unmount\", id]");
    const int32_t i = node_arg(b, a[1], "its id");
    if (i < 0) return 0;
    if (b->u->nodes[i].mount < 0) return refuse(b, "node %u is not mounted", b->u->nodes[i].id);
    return unmount(b, i);
}

static int name_ok(const char *s) {
    const size_t n = strlen(s);
    if (!n || n > 64) return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') ||
              strchr("._:-", s[i])))
            return 0;
    return 1;
}

static int op_mount(Batch *b, const ModJson *const *a, int n) {
    ModUi *u = b->u;
    if (n != 3 && n != 4) return refuse(b, "[\"mount\", id, surface, opts]");
    const int32_t i = node_arg(b, a[1], "its id");
    if (i < 0) return 0;
    UiNode *nd = &u->nodes[i];
    if (a[2]->type != MOD_JSON_STRING)
        return refuse(b, "the surface is \"hud\", \"window\", \"settings\", \"debug\", \"world\" or \"slot\"");
    const char *sname = a[2]->str;
    const int surface = !strcmp(sname, "hud") ? SURF_HUD : !strcmp(sname, "window") ? SURF_WINDOW
                      : !strcmp(sname, "settings") ? SURF_SETTINGS : !strcmp(sname, "debug") ? SURF_DEBUG
                      : !strcmp(sname, "world") ? SURF_WORLD : !strcmp(sname, "slot") ? SURF_SLOT : 0;
    if (!surface)
        return refuse(b, "\"%.20s\" is no surface: \"hud\", \"window\", \"settings\", \"debug\", \"world\" or \"slot\"",
                      sname);
    /* each surface's permission (spec 11.6; api.toml's ui.*): longshot/ui's mount() throws PermissionError first, so a batch
       refused here is a reconciler that did not ask (a fault). A slot is drawn inside another mod's surface: any of the three */
    const lsapi_perm_bits g = u->m ? u->m->granted : 0;
    const lsapi_perm_bits ui_any = LSAPI_PERM_BIT(LSAPI_PERM_UI_HUD) | LSAPI_PERM_BIT(LSAPI_PERM_UI_WINDOW) | LSAPI_PERM_BIT(LSAPI_PERM_UI_SETTINGS);
    /* (World is drawn with the HUD, over the game's picture, display only: ui.hud's, not the spec's gfx.world, which is the
       world layer's depth-tested drawing; assets/modding/docs/ui.md "World". A debug page is a page of the mod's that the player
       opens, from its page in the Mods tab or by its key, as the settings page is: ui.settings's) */
    const int need = surface == SURF_HUD || surface == SURF_WORLD ? LSAPI_PERM_UI_HUD : surface == SURF_WINDOW ? LSAPI_PERM_UI_WINDOW
                   : surface == SURF_SETTINGS || surface == SURF_DEBUG ? LSAPI_PERM_UI_SETTINGS : -1;
    if (need >= 0 ? !(g >> need & 1u) : !(g & ui_any))
        return refuse(b, "mounting on \"%s\" needs the permission %s (mod.json's \"permissions\", granted by the player)", sname,
                      surface == SURF_HUD || surface == SURF_WORLD ? "ui.hud" : surface == SURF_WINDOW ? "ui.window"
                      : surface == SURF_SETTINGS || surface == SURF_DEBUG ? "ui.settings" : "ui.hud, ui.window or ui.settings");
    const ModJson *opts = n == 4 ? a[3] : NULL;
    if (opts && opts->type != MOD_JSON_OBJECT && opts->type != MOD_JSON_NULL) return refuse(b, "opts are an object");
    if (nd->parent >= 0) return refuse(b, "node %u is in a tree: a root is mounted, not a child", nd->id);
    /* the root's element: the surface's own, or any element but a surface (a slot's: never a surface) */
    const int own = surface == SURF_HUD ? MKWVK_UI_HUD : surface == SURF_WINDOW ? MKWVK_UI_WINDOW
                  : surface == SURF_SETTINGS ? MKWVK_UI_SETTINGS_PAGE : surface == SURF_WORLD ? MKWVK_UI_WORLD
                  : surface == SURF_DEBUG ? MKWVK_UI_DEBUG_PAGE : 0;
    if ((E_SURFACES & (1u << nd->type)) && nd->type != own)
        return refuse(b, "a %s cannot be mounted on \"%s\"", type_names[nd->type], sname);
    /* the opts */
    UiMount want;
    memset(&want, 0, sizeof want);
    want.node = i, want.surface = (uint8_t)surface, want.focus = 0;   /* (a window takes the focus only when asked) */
    char *strs[4] = {NULL, NULL, NULL, NULL};   /* key, title, owner, slot */
    if (opts && opts->type == MOD_JSON_OBJECT)
        for (const ModJson *v = opts->child; v; v = v->next) {
            const char *k = v->key;
            if (surface == SURF_HUD && !strcmp(k, "region") && enum_of(v, region_names) >= 0)
                want.region = (uint8_t)enum_of(v, region_names), want.has_region = 1;
            else if (surface == SURF_HUD && !strcmp(k, "anchor") && enum_of(v, anchor_names) >= 0)
                want.anchor = (uint8_t)(enum_of(v, anchor_names) + 1), want.has_anchor = 1;
            else if (surface == SURF_HUD && !strcmp(k, "margin") && v->type == MOD_JSON_NUMBER && v->num >= 0 && v->num <= 512)
                want.margin = (float)v->num, want.has_margin = 1;
            else if (surface == SURF_HUD && !strcmp(k, "hideWithGame") && (v->type == MOD_JSON_TRUE || v->type == MOD_JSON_FALSE))
                want.shown_alone = v->type == MOD_JSON_FALSE;
            else if (surface == SURF_WINDOW && !strcmp(k, "id") && v->type == MOD_JSON_STRING && name_ok(v->str))
                strs[0] = v->str;
            else if (surface == SURF_WINDOW && !strcmp(k, "title") && v->type == MOD_JSON_STRING && strlen(v->str) <= 256)
                strs[1] = v->str;
            else if (surface == SURF_WINDOW && !strcmp(k, "focus") && (v->type == MOD_JSON_TRUE || v->type == MOD_JSON_FALSE))
                want.focus = v->type == MOD_JSON_TRUE;
            else if (surface == SURF_SLOT && !strcmp(k, "mod") && v->type == MOD_JSON_STRING && strlen(v->str) <= 256)
                strs[2] = v->str;
            else if (surface == SURF_SLOT && !strcmp(k, "name") && v->type == MOD_JSON_STRING && name_ok(v->str))
                strs[3] = v->str;
            else if (surface == SURF_WORLD && !strcmp(k, "at") && at_of(v, &want.at))
                want.has_at = 1;
            else if (surface == SURF_WORLD && !strcmp(k, "offset") && vec_of(v, -100, 100, want.offset))
                want.has_offset = 1;
            else if (surface == SURF_WORLD && !strcmp(k, "maxDistance") && v->type == MOD_JSON_NUMBER && v->num >= 0.5 &&
                     v->num <= MODUI_WORLD_FAR)
                want.max_distance = (float)v->num, want.has_max = 1;
            else if (surface == SURF_WORLD && !strcmp(k, "fade") && v->type == MOD_JSON_NUMBER && v->num >= 0 &&
                     v->num <= MODUI_WORLD_FAR)
                want.fade = (float)v->num, want.has_fade = 1;
            else if (surface == SURF_WORLD && !strcmp(k, "occlude") && (v->type == MOD_JSON_TRUE || v->type == MOD_JSON_FALSE))
                want.occlude = v->type == MOD_JSON_TRUE ? MKWVK_UI_OCCLUDE_HIDE : MKWVK_UI_OCCLUDE_NONE, want.has_occlude = 1;
            else if (surface == SURF_WORLD && !strcmp(k, "occlude") && enum_of(v, occlude_names) >= 0)
                want.occlude = (uint8_t)enum_of(v, occlude_names), want.has_occlude = 1;
            else
                return refuse(b, "\"%s\"'s opts take no \"%.40s\" of that value (docs/modding/ui-channel.md, Surfaces)", sname, k);
        }
    if (surface == SURF_WINDOW && !strs[0]) {   /* (the Window element's id, else none) */
        if (nd->props && nd->props->s[S_ID]) strs[0] = nd->props->s[S_ID];
        else return refuse(b, "a window needs an id (its opts' \"id\", or the Window's)");
    }
    if (surface == SURF_SLOT && (!strs[2] || !strs[3])) return refuse(b, "a slot's opts are {mod: its owner's id, name}");
    if (surface == SURF_WORLD && !want.has_at && !(nd->type == MKWVK_UI_WORLD && nd->props && (nd->props->has >> P_AT & 1)))
        return refuse(b, "a World root needs a place: its opts' \"at\", or the World's");
    /* mounted already: a window the player closed opens again; anything else is refused */
    if (nd->mount >= 0) {
        UiMount *mt = &u->mounts[nd->mount];
        if (!(mt->surface == SURF_WINDOW && surface == SURF_WINDOW && mt->closed))
            return refuse(b, "node %u is mounted already", nd->id);
    }
    /* the caps, and the uniqueness of a window's id and of the settings page */
    int windows = 0, huds = 0, fills = 0, worlds = 0, k = -1;
    for (int j = 0; j < MOUNTS; j++) {
        const UiMount *mt = &u->mounts[j];
        if (mt->node < 0) {
            if (k < 0) k = j;
            continue;
        }
        if (mt->node == i) continue;
        windows += mt->surface == SURF_WINDOW, huds += mt->surface == SURF_HUD, fills += mt->surface == SURF_SLOT;
        worlds += mt->surface == SURF_WORLD;
        if (surface == SURF_SETTINGS && mt->surface == SURF_SETTINGS) return refuse(b, "the mod's settings page is mounted already");
        if (surface == SURF_DEBUG && mt->surface == SURF_DEBUG) return refuse(b, "the mod's debug page is mounted already");
        if (surface == SURF_WINDOW && mt->surface == SURF_WINDOW && mt->key && !strcmp(mt->key, strs[0]))
            return refuse(b, "the mod has a window \"%s\" already", strs[0]);
    }
    if (surface == SURF_WINDOW && windows >= MODUI_WINDOWS) return refuse(b, "a mod may have %d windows", MODUI_WINDOWS);
    if (surface == SURF_HUD && huds >= MODUI_HUD_ROOTS) return refuse(b, "a mod may have %d HUD roots", MODUI_HUD_ROOTS);
    if (surface == SURF_SLOT && fills >= MODUI_SLOT_FILLS) return refuse(b, "a mod may fill %d slots", MODUI_SLOT_FILLS);
    if (surface == SURF_WORLD && worlds >= MODUI_WORLD_ROOTS) return refuse(b, "a mod may have %d World roots", MODUI_WORLD_ROOTS);
    if (nd->mount >= 0) k = nd->mount;
    if (k < 0) return refuse(b, "the mod's mounts are full");
    if (!journal_mount(b, k, i)) return 0;
    UiMount *mt = &u->mounts[k];
    free(mt->key), free(mt->title), free(mt->owner), free(mt->slot);
    *mt = want;
    if ((strs[0] && !(mt->key = strdup(strs[0]))) || (strs[1] && !(mt->title = strdup(strs[1]))) ||
        (strs[2] && !(mt->owner = strdup(strs[2]))) || (strs[3] && !(mt->slot = strdup(strs[3]))))
        return refuse(b, "out of memory");
    mt->order = ++mount_order;
    mt->opened = ++open_serial;
    if (surface == SURF_DEBUG) mt->closed = 1;   /* (a debug page starts closed: the player opens it, MKWVK_UI_EVENT_OPEN) */
    nd->mount = k;
    dirty = 1;
    return 1;
}

static int op_slot(Batch *b, const ModJson *const *a, int n) {
    ModUi *u = b->u;
    if (n != 3) return refuse(b, "[\"slot\", id, name or null]");
    const int32_t i = node_arg(b, a[1], "its id");
    if (i < 0) return 0;
    UiNode *nd = &u->nodes[i];
    char *name = NULL;
    if (a[2]->type != MOD_JSON_NULL) {
        if (a[2]->type != MOD_JSON_STRING || !name_ok(a[2]->str))
            return refuse(b, "a slot's name is 1 to 64 of a-z, A-Z, 0-9, '.', '_', ':' and '-'");
        if (!(E_PARENTS & (1u << nd->type)) || (E_SURFACES & (1u << nd->type)) || nd->type == MKWVK_UI_TABS)
            return refuse(b, "a %s cannot be a slot (a slot holds other mods' roots: a container, a Button or a Badge)",
                          type_names[nd->type]);
        for (int32_t c = 0; c < u->nnodes; c++)
            if (c != i && u->nodes[c].id && !u->nodes[c].dead && u->nodes[c].slot && !strcmp(u->nodes[c].slot, a[2]->str))
                return refuse(b, "the mod has a slot \"%s\" already (node %u)", a[2]->str, u->nodes[c].id);
        if (!nd->slot && u->nslots >= MODUI_SLOTS) return refuse(b, "a mod may declare %d slots", MODUI_SLOTS);
        if (!(name = strdup(a[2]->str))) return refuse(b, "out of memory");
    }
    const Undo e = {U_SLOT, i, -1, -1, nd->slot, 0, 0, 0, {0}, 0};
    if (!journal(b, &e)) return free(name), 0;
    if (nd->slot && !name) u->nslots--;
    if (!nd->slot && name) u->nslots++;
    nd->slot = name;
    return 1;
}

/* Every tree's depth within MODUI_DEPTH: 1, or 0 with the refusal said */
static int depth_ok(Batch *b) {
    ModUi *u = b->u;
    for (int32_t r = 0; r < u->nnodes; r++) {
        if (!u->nodes[r].id || u->nodes[r].dead || u->nodes[r].parent >= 0) continue;
        int depth = 1;
        for (int32_t c = r;;) {
            if (depth > MODUI_DEPTH) return refuse(b, "node %u's tree is deeper than %d", u->nodes[r].id, MODUI_DEPTH);
            if (u->nodes[c].first >= 0) {
                c = u->nodes[c].first, depth++;
                continue;
            }
            while (c != r && u->nodes[c].next < 0) c = u->nodes[c].parent, depth--;
            if (c == r) break;
            c = u->nodes[c].next;
        }
    }
    return 1;
}

/* ---- a Canvas's draw list: ["draw", id, commands] (spec 11.2) ---- */

/* One block: this, then its commands, points, images and text. Never changed once made: the node holds it, and each
   snapshot that lists it (refs, the main thread's). While its node has it, its images' tree references are held */
typedef struct UiDraw {
    int refs;
    int held;
    MkwVkUiDrawList list;
    ModUiImage **images;      /* the images its commands name, each once */
    int nimages;
} UiDraw;

static void draw_unref(UiDraw *d) {
    if (d && !--d->refs) free(d);
}

/* Its node lets go of it (a new list, the node freed, the batch that gave it refused): its images with it */
static void draw_let_go(UiDraw *d) {
    if (!d) return;
    if (d->held)
        for (int i = 0; i < d->nimages; i++) modui_image_drop(d->images[i]);
    d->held = 0;
    draw_unref(d);
}

typedef struct {
    MkwVkUiDrawCmd *cmds;
    float *points;
    char *text;
    ModUiImage **images;
    int ncmds, nimages;
    size_t npoints, ntext;
} DrawParts;

static void parts_free(DrawParts *p) {
    for (int i = 0; i < p->nimages; i++) modui_image_drop(p->images[i]);
    free(p->cmds), free(p->points), free(p->text), free(p->images);
}

static int draw_num(const ModJson *v, double lo, double hi, float *out) {
    if (!v || v->type != MOD_JSON_NUMBER || !(v->num >= lo && v->num <= hi)) return 0;
    *out = (float)v->num;
    return 1;
}

/* A command's colour: null (none), a token, "#rrggbb" or "#rrggbbaa" */
static int draw_color(const ModJson *v, uint8_t *kind, uint32_t *rgba) {
    static const char *const tokens[] = {"accent", "muted", "danger", "ink", NULL};
    *rgba = 0;
    if (v->type == MOD_JSON_NULL) return *kind = MKWVK_UI_DRAW_NONE, 1;
    if (v->type != MOD_JSON_STRING) return 0;
    const int e = enum_of(v, tokens);
    if (e >= 0) return *kind = (uint8_t)(MKWVK_UI_COLOR_ACCENT + e), 1;
    const size_t n = strlen(v->str);
    unsigned x = 0;
    int used = 0;
    if ((n != 7 && n != 9) || v->str[0] != '#') return 0;
    for (size_t i = 1; i < n; i++)
        if (!strchr("0123456789abcdefABCDEF", v->str[i])) return 0;
    if (sscanf(v->str + 1, "%x%n", &x, &used) != 1 || used != (int)n - 1) return 0;
    *kind = MKWVK_UI_COLOR_RGB;
    *rgba = n == 7 ? (uint32_t)x << 8 | 0xFFu : (uint32_t)x;
    return 1;
}

static const char *const draw_names[] = {"", "rect", "line", "circle", "path", "text", "image", "clip", "unclip"};
static const int draw_parts[] = {0, 9, 7, 7, 6, 8, 8, 5, 1};   /* (each command's length, its name included) */
static const char *const draw_forms[] = {"",
    "[\"rect\", x, y, w, h, fill, stroke, lineWidth, radius]", "[\"line\", x1, y1, x2, y2, color, lineWidth]",
    "[\"circle\", x, y, r, fill, stroke, lineWidth]", "[\"path\", [x0, y0, x1, y1, ...], fill, stroke, lineWidth, closed]",
    "[\"text\", x, y, text, color, size, align, bold]", "[\"image\", src, x, y, w, h, tint, fit]", "[\"clip\", x, y, w, h]",
    "[\"unclip\"]"};

/* One command into parts: 1, or 0 with the refusal said (k: its index, depth: the clips open) */
static int draw_one(Batch *b, DrawParts *dp, const ModJson *c, int k, int *depth) {
    if (c->type != MOD_JSON_ARRAY || !c->child || c->child->type != MOD_JSON_STRING)
        return refuse(b, "command %d: a command is an array that starts with its name (rect, line, circle, path, text, image, "
                      "clip, unclip)", k);
    int op = 1;
    while (op <= MKWVK_UI_DRAW_UNCLIP && strcmp(draw_names[op], c->child->str)) op++;
    if (op > MKWVK_UI_DRAW_UNCLIP)
        return refuse(b, "command %d: \"%.20s\" is no command (rect, line, circle, path, text, image, clip, unclip)", k,
                      c->child->str);
    if (c->count != draw_parts[op]) return refuse(b, "command %d (%s) is %s", k, draw_names[op], draw_forms[op]);
    const ModJson *a[9];
    int n = 0;
    for (const ModJson *v = c->child; v && n < 9; v = v->next) a[n++] = v;
    MkwVkUiDrawCmd *d = &dp->cmds[dp->ncmds];
    memset(d, 0, sizeof *d);
    d->op = (uint8_t)op;
    d->fill = d->stroke = MKWVK_UI_DRAW_NONE;
    const double C = MODUI_DRAW_COORD;
#define NUM(i, lo, hi, field, what)                                                                                         \
    if (!draw_num(a[i], lo, hi, &d->field))                                                                                 \
        return refuse(b, "command %d (%s): %s is a number from %g to %g", k, draw_names[op], what, (double)(lo), (double)(hi));
#define COLOR(i, kind, rgba, what)                                                                                          \
    if (!draw_color(a[i], &d->kind, &d->rgba))                                                                              \
        return refuse(b, "command %d (%s): %s is null, \"accent\", \"muted\", \"danger\", \"ink\", \"#rrggbb\" or \"#rrggbbaa\"", \
                      k, draw_names[op], what);
    switch (op) {
    case MKWVK_UI_DRAW_RECT:
        NUM(1, -C, C, x, "x") NUM(2, -C, C, y, "y") NUM(3, 0, C, w, "w") NUM(4, 0, C, h, "h")
        COLOR(5, fill, fill_rgba, "fill") COLOR(6, stroke, stroke_rgba, "stroke")
        NUM(7, 0, 64, line, "lineWidth") NUM(8, 0, C / 2, radius, "radius")
        break;
    case MKWVK_UI_DRAW_LINE:
        NUM(1, -C, C, x, "x1") NUM(2, -C, C, y, "y1") NUM(3, -C, C, w, "x2") NUM(4, -C, C, h, "y2")
        COLOR(5, fill, fill_rgba, "color") NUM(6, 0, 64, line, "lineWidth")
        break;
    case MKWVK_UI_DRAW_CIRCLE:
        NUM(1, -C, C, x, "x") NUM(2, -C, C, y, "y") NUM(3, 0, C / 2, w, "r")
        COLOR(4, fill, fill_rgba, "fill") COLOR(5, stroke, stroke_rgba, "stroke") NUM(6, 0, 64, line, "lineWidth")
        break;
    case MKWVK_UI_DRAW_PATH: {
        const ModJson *pts = a[1];
        if (pts->type != MOD_JSON_ARRAY || pts->count % 2 || pts->count < 4 || pts->count > 2 * MODUI_PATH_POINTS)
            return refuse(b, "command %d (path): its points are [x0, y0, x1, y1, ...], 2 to %d points", k, MODUI_PATH_POINTS);
        if (dp->npoints + (size_t)pts->count / 2 > MODUI_CANVAS_POINTS)
            return refuse(b, "command %d (path): a canvas's paths have at most %d points together", k, MODUI_CANVAS_POINTS);
        float *grown = (float *)realloc(dp->points, sizeof *grown * (dp->npoints * 2 + (size_t)pts->count));
        if (!grown) return refuse(b, "out of memory");
        dp->points = grown;
        d->first = (uint32_t)dp->npoints, d->count = (uint32_t)pts->count / 2;
        size_t at = dp->npoints * 2;
        for (const ModJson *v = pts->child; v; v = v->next, at++)
            if (!draw_num(v, -C, C, &dp->points[at]))
                return refuse(b, "command %d (path): a point's x and y are numbers from %g to %g", k, -C, C);
        dp->npoints += d->count;
        COLOR(2, fill, fill_rgba, "fill") COLOR(3, stroke, stroke_rgba, "stroke") NUM(4, 0, 64, line, "lineWidth")
        if (a[5]->type != MOD_JSON_TRUE && a[5]->type != MOD_JSON_FALSE)
            return refuse(b, "command %d (path): closed is true or false", k);
        d->closed = a[5]->type == MOD_JSON_TRUE;
        break;
    }
    case MKWVK_UI_DRAW_TEXT: {
        NUM(1, -C, C, x, "x") NUM(2, -C, C, y, "y")
        if (a[3]->type != MOD_JSON_STRING || strlen(a[3]->str) > MODUI_DRAW_TEXT)
            return refuse(b, "command %d (text): its text is a string of at most %d bytes", k, MODUI_DRAW_TEXT);
        const size_t len = strlen(a[3]->str);
        if (dp->ntext + len > MODUI_CANVAS_TEXT)
            return refuse(b, "command %d (text): a canvas's texts are at most %d bytes together", k, MODUI_CANVAS_TEXT);
        char *grown = (char *)realloc(dp->text, dp->ntext + len + 1);
        if (!grown) return refuse(b, "out of memory");
        dp->text = grown;
        memcpy(dp->text + dp->ntext, a[3]->str, len);
        d->first = (uint32_t)dp->ntext, d->count = (uint32_t)len;
        dp->ntext += len;
        COLOR(4, fill, fill_rgba, "color") NUM(5, 8, 96, line, "size")
        static const char *const aligns[] = {"start", "center", "end", NULL};
        const int al = enum_of(a[6], aligns);
        if (al < 0) return refuse(b, "command %d (text): align is \"start\", \"center\" or \"end\"", k);
        d->align = (uint8_t)al;
        if (a[7]->type != MOD_JSON_TRUE && a[7]->type != MOD_JSON_FALSE) return refuse(b, "command %d (text): bold is true or false", k);
        d->bold = a[7]->type == MOD_JSON_TRUE;
        break;
    }
    case MKWVK_UI_DRAW_IMAGE: {
        if (a[1]->type != MOD_JSON_STRING) return refuse(b, "command %d (image): its src is a path of the mod's folder", k);
        NUM(2, -C, C, x, "x") NUM(3, -C, C, y, "y") NUM(4, 0, C, w, "w") NUM(5, 0, C, h, "h")
        COLOR(6, fill, fill_rgba, "tint")
        const int fit = enum_of(a[7], fit_names);
        if (fit < 0) return refuse(b, "command %d (image): fit is \"contain\", \"cover\", \"fill\" or \"none\"", k);
        d->align = (uint8_t)fit;
        char why[200];
        ModUiImage *img = modui_image_get(&b->u->images, a[1]->str, why, sizeof why);
        if (!img) return refuse(b, "command %d (image): %s", k, why);
        d->image = modui_image_id(img);
        int seen = 0;
        for (int i = 0; i < dp->nimages && !seen; i++) seen = dp->images[i] == img;
        if (seen) {
            modui_image_drop(img);   /* (one reference a list, whatever its commands) */
        } else {
            ModUiImage **grown = (ModUiImage **)realloc(dp->images, sizeof *grown * (size_t)(dp->nimages + 1));
            if (!grown) return modui_image_drop(img), refuse(b, "out of memory");
            dp->images = grown;
            dp->images[dp->nimages++] = img;
        }
        break;
    }
    case MKWVK_UI_DRAW_CLIP:
        NUM(1, -C, C, x, "x") NUM(2, -C, C, y, "y") NUM(3, 0, C, w, "w") NUM(4, 0, C, h, "h")
        if (++*depth > MODUI_CLIP_DEPTH) return refuse(b, "command %d (clip): clips go %d deep at most", k, MODUI_CLIP_DEPTH);
        break;
    case MKWVK_UI_DRAW_UNCLIP:
        if (!*depth) return refuse(b, "command %d (unclip): no clip is open", k);
        --*depth;
        break;
    }
#undef NUM
#undef COLOR
    dp->ncmds++;
    return 1;
}

/* The list of a "draw" op into one block (its images' tree references held), or NULL with the refusal said; an empty list
   is NULL too, with *empty set */
static UiDraw *draw_make(Batch *b, const ModJson *list, int *empty) {
    *empty = 0;
    if (!list->count) return *empty = 1, NULL;
    DrawParts dp;
    memset(&dp, 0, sizeof dp);
    if (!(dp.cmds = (MkwVkUiDrawCmd *)malloc(sizeof *dp.cmds * (size_t)list->count))) return refuse(b, "out of memory"), NULL;
    int k = 0, depth = 0;
    for (const ModJson *c = list->child; c; c = c->next, k++)
        if (!draw_one(b, &dp, c, k, &depth)) return parts_free(&dp), NULL;
    const size_t cmds = sizeof(MkwVkUiDrawCmd) * (size_t)dp.ncmds, pts = sizeof(float) * 2 * dp.npoints,
                 imgs = sizeof(ModUiImage *) * (size_t)dp.nimages;
    UiDraw *d = (UiDraw *)malloc(sizeof *d + cmds + pts + imgs + dp.ntext);
    if (!d) return parts_free(&dp), refuse(b, "out of memory"), NULL;
    char *at = (char *)(d + 1);
    MkwVkUiDrawCmd *c = (MkwVkUiDrawCmd *)at;
    memcpy(c, dp.cmds, cmds), at += cmds;
    float *p = (float *)at;
    if (pts) memcpy(p, dp.points, pts);
    at += pts;
    ModUiImage **im = (ModUiImage **)at;
    if (imgs) memcpy(im, dp.images, imgs);
    at += imgs;
    if (dp.ntext) memcpy(at, dp.text, dp.ntext);
    d->refs = 1, d->held = 1;
    d->list.ncmds = (uint32_t)dp.ncmds, d->list.npoints = (uint32_t)dp.npoints, d->list.ntext = (uint32_t)dp.ntext;
    d->list.cmds = c, d->list.points = p, d->list.text = at;
    d->images = im, d->nimages = dp.nimages;
    dp.nimages = 0;   /* (the references are the block's now) */
    parts_free(&dp);
    return d;
}

static int op_draw(Batch *b, const ModJson *const *a, int n) {
    if (n != 3) return refuse(b, "[\"draw\", id, commands]");
    const int32_t i = node_arg(b, a[1], "its id");
    if (i < 0) return 0;
    UiNode *nd = &b->u->nodes[i];
    if (nd->type != MKWVK_UI_CANVAS) return refuse(b, "node %u is a %s: only a Canvas draws", nd->id, type_names[nd->type]);
    if (a[2]->type != MOD_JSON_ARRAY) return refuse(b, "a draw list is an array of commands");
    if (a[2]->count > MODUI_CANVAS_CMDS)
        return refuse(b, "a Canvas draws at most %d commands (it has %d)", MODUI_CANVAS_CMDS, a[2]->count);
    int empty = 0;
    UiDraw *d = draw_make(b, a[2], &empty);
    if (!d && !empty) return 0;
    const Undo e = {U_DRAW, i, -1, -1, nd->draw, 0, 0, 0, {0}, 0};
    if (!journal(b, &e)) return draw_let_go(d), 0;
    nd->draw = d;
    b->drew = 1;
    return 1;
}

/* The mod's live canvases draw at most MODUI_DRAW_CMDS commands together: 1, or 0 with the refusal said */
static int draws_ok(Batch *b) {
    const ModUi *u = b->u;
    long total = 0;
    for (int32_t i = 0; i < u->nnodes; i++)
        if (u->nodes[i].id && !u->nodes[i].dead && u->nodes[i].draw) total += u->nodes[i].draw->list.ncmds;
    if (total > MODUI_DRAW_CMDS)
        return refuse(b, "the mod's canvases would draw %ld commands together, over the %d a mod's may", total, MODUI_DRAW_CMDS);
    return 1;
}

static const struct {
    const char *name;
    int (*fn)(Batch *, const ModJson *const *, int);
} ops[] = {{"create", op_create}, {"set", op_set},         {"text", op_text},   {"insert", op_insert},
           {"remove", op_remove}, {"reset", op_reset}, {"mount", op_mount},     {"unmount", op_unmount}, {"slot", op_slot},
           {"draw", op_draw}};

static int fault(ModRt *m, const char *why) {
    modrt_fault(m, "longshot/ui commit", why);
    return 0;
}

static int commit_json(ModRt *m, const char *text, size_t len, char *why, size_t why_cap);
static int64_t parse_ns;   /* (the last commit_json's time parsing its text; the rest is applying it) */
int modui_commit_json(ModRt *m, const char *text, size_t len, char *why, size_t why_cap) {
    const int64_t t0 = hos_now_ns();
    parse_ns = 0;
    const int ok = commit_json(m, text, len, why, why_cap);
    const int64_t took = hos_now_ns() - t0;
    if (m && m->ui) {
        ModUi *u = m->ui;
        u->commit_ns += took, u->commit_bytes += len;
        u->cost.commits++, u->cost.bytes += (int64_t)len;
        u->cost.parse_ns += parse_ns, u->cost.apply_ns += took - parse_ns;
    }
    return ok;
}

int modui_nodes(const ModRt *m) { return m && m->ui ? m->ui->live : 0; }

int modui_cost(const ModRt *m, ModUiCost *out) {
    memset(out, 0, sizeof *out);
    if (!m) {
        *out = snap_cost;
        return 1;
    }
    if (!m->ui) return 0;
    *out = m->ui->cost;
    return 1;
}

static int commit_json(ModRt *m, const char *text, size_t len, char *why, size_t why_cap) {
    char own[320];
    if (!why || !why_cap) why = own, why_cap = sizeof own;
    why[0] = 0;
    if (!m || m->stopped) return snprintf(why, why_cap, "the mod is stopped"), 0;
    if (len > MODUI_BATCH_BYTES) {
        snprintf(why, why_cap, "the batch is %zu bytes of JSON, over the %d a batch may be", len, MODUI_BATCH_BYTES);
        return fault(m, why);
    }
    char jwhy[200];
    const int64_t p0 = hos_now_ns();
    ModJson *root = mod_json_parse_members(text, len, MODUI_MEMBERS, jwhy, sizeof jwhy);
    parse_ns = hos_now_ns() - p0;
    if (!root) {
        snprintf(why, why_cap, "the batch is not JSON the host takes: %s", jwhy);
        return fault(m, why);
    }
    if (root->type != MOD_JSON_ARRAY) {
        mod_json_free(root);
        snprintf(why, why_cap, "a batch is an array of ops");
        return fault(m, why);
    }
    if (root->count > MODUI_OPS) {   /* (mod_json refuses more first: the same cap, MODUI_OPS values in one array) */
        mod_json_free(root);
        snprintf(why, why_cap, "a batch has at most %d ops", MODUI_OPS);
        return fault(m, why);
    }
    ModUi *u = m->ui ? m->ui : ui_new(m);
    if (!u) {
        mod_json_free(root);
        snprintf(why, why_cap, "out of memory");
        return fault(m, why);
    }
    u->commit_ops += root->count;
    u->cost.ops += root->count;
    Batch b = {u, why, why_cap, -1, NULL, NULL, 0, 0, 0, 0};
    int ok = 1, index = 0;
    for (const ModJson *op = root->child; ok && op; op = op->next, index++) {
        b.op = index, b.opname = NULL;
        const ModJson *a[5];
        int n = 0;
        if (op->type != MOD_JSON_ARRAY || !op->child || op->child->type != MOD_JSON_STRING) {
            ok = refuse(&b, "an op is an array that starts with its name");
            break;
        }
        for (const ModJson *v = op->child; v && n < 5; v = v->next) a[n++] = v;
        if (op->count > 4) {
            ok = refuse(&b, "too many parts");
            break;
        }
        b.opname = a[0]->str;
        size_t k = 0;
        while (k < sizeof ops / sizeof *ops && strcmp(ops[k].name, a[0]->str)) k++;
        if (k == sizeof ops / sizeof *ops) {
            b.opname = NULL;
            ok = refuse(&b, "\"%.20s\" is no op: create, set, text, insert, remove, reset, mount, unmount, slot, draw", a[0]->str);
            break;
        }
        ok = ops[k].fn(&b, a, n);
    }
    b.op = -1;
    if (ok && b.linked) ok = depth_ok(&b);
    if (ok && b.drew) ok = draws_ok(&b);
    if (ok) {
        keep(&b);
        dirty = 1;
    } else {
        rollback(&b);
    }
    free(b.undo);
    mod_json_free(root);
    return ok ? 1 : fault(m, why);
}

/* ---- the mods: gone, and their events ---- */

static ModUi *ui_by_serial(uint32_t serial) {
    for (int i = 0; i < nuis; i++)
        if (uis[i]->serial == serial) return uis[i];
    return NULL;
}

void modrt_ui_set_event_sink(ModRt *m, ModUiEventSink sink, void *user) {
    ModUi *u = m->ui ? m->ui : ui_new(m);
    if (!u) return;
    u->sink = sink, u->sink_user = user;
}

void modui_mod_gone(ModRt *m) {
    ModUi *u = m->ui;
    if (!u) return;
#ifndef MODUI_NO_JS
    if (m->cx) JS_FreeValue(m->cx, u->js_events), JS_FreeValue(m->cx, u->js_flush);
#endif
    u->js_events = u->js_flush = JS_UNDEFINED;
    for (int i = 0; i < nuis; i++)
        if (uis[i] == u) {
            uis[i] = uis[--nuis];
            break;
        }
    ui_free(u);
    m->ui = NULL;
    dirty = 1;
}

const char *modui_event_name(int kind) {
    static const char *const names[MKWVK_UI_EVENT_COUNT] = {"", "press", "change", "submit", "focus", "blur", "close", "layout",
                                                            "occluded", "move", "resize", "pointer", "open"};
    return kind > 0 && kind < MKWVK_UI_EVENT_COUNT ? names[kind] : "";
}

typedef struct {
    MkwVkUiEvent e;
    char *text;               /* (malloc'd copy) */
} Posted;
static Posted ring[MODUI_EVENTS];
static int ring_first, ring_n;
static char ring_lock;
static uint64_t ring_dropped;

static void lock(void) {
    while (__atomic_test_and_set(&ring_lock, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&ring_lock, __ATOMIC_RELAXED)) {
        }
}
static void unlock(void) { __atomic_clear(&ring_lock, __ATOMIC_RELEASE); }

void modui_host_post(const MkwVkUiEvent *e) {
    if (!e || e->kind < MKWVK_UI_EVENT_PRESS || e->kind >= MKWVK_UI_EVENT_COUNT) return;
    char *text = NULL;
    if (e->value_kind == MKWVK_UI_VALUE_POINTER) {   /* (a pointer's kind: one of four words, else not an event) */
        static const char *const kinds[] = {"move", "down", "up", "leave"};
        int ok = 0;
        for (int i = 0; i < 4 && !ok; i++)
            ok = e->text && e->text_len == strlen(kinds[i]) && !memcmp(e->text, kinds[i], e->text_len);
        if (!ok || e->kind != MKWVK_UI_EVENT_POINTER) return;
    }
    if (e->value_kind == MKWVK_UI_VALUE_TEXT || e->value_kind == MKWVK_UI_VALUE_POINTER) {
        const uint32_t n = e->text && e->text_len <= MODUI_TEXT_BYTES ? e->text_len : 0;
        if (!(text = (char *)malloc(n + 1))) return;
        if (n) memcpy(text, e->text, n);
        text[n] = 0;
    }
    lock();
    if (ring_n == MODUI_EVENTS) {
        ring_dropped++;
        unlock();
        free(text);
        return;
    }
    Posted *p = &ring[(ring_first + ring_n++) % MODUI_EVENTS];
    p->e = *e;
    p->e.text = NULL;
    p->text = text;
    if (text) p->e.text_len = (uint32_t)strlen(text);
    unlock();
}

void modui_frame_begin(void) {
    static Posted taken[MODUI_EVENTS];
    static uint64_t told_dropped;
    if (!__atomic_load_n(&ring_n, __ATOMIC_RELAXED)) return;
    lock();
    const int n = ring_n;
    for (int i = 0; i < n; i++) taken[i] = ring[(ring_first + i) % MODUI_EVENTS];
    ring_first = (ring_first + n) % MODUI_EVENTS, ring_n = 0;
    const uint64_t dropped = ring_dropped;
    unlock();
    if (dropped != told_dropped) {
        hos_log_at(MODRT_LOG_WARN, "script runtime: the mods' UI dropped %llu events (more than %d in a frame)",
                   (unsigned long long)(dropped - told_dropped), MODUI_EVENTS);
        told_dropped = dropped;
    }
    /* a window the player closed: hidden at once, whatever the mod does with the event (it is a notice: a mod cannot keep
       it open but by opening it again), and no input from it after its close, in the order they came */
    for (int i = 0; i < n; i++) {
        ModUi *u = ui_by_serial(taken[i].e.mod);
        int32_t node = u ? find(u, taken[i].e.node) : -1;
        while (node >= 0 && u->nodes[node].parent >= 0) node = u->nodes[node].parent;   /* (its tree's root) */
        UiMount *mt = node >= 0 && u->nodes[node].mount >= 0 ? &u->mounts[u->nodes[node].mount] : NULL;
        if (taken[i].e.kind == MKWVK_UI_EVENT_OCCLUDED) {   /* (the host's own: a World root behind the scene, or out) */
            if (mt && mt->surface == SURF_WORLD) mt->occluded = taken[i].e.a != 0;
            taken[i].e.kind = 0;   /* (never the mod's) */
            continue;
        }
        if (mt && mt->surface == SURF_DEBUG && taken[i].e.kind == MKWVK_UI_EVENT_OPEN) {
            /* (the player opened the debug page: open from the next snapshot, drawn fullscreen with the focus; one notice) */
            if (!mt->closed) taken[i].e.kind = 0;
            else mt->closed = 0, mt->opened = ++open_serial, dirty = 1;
            continue;
        }
        if (taken[i].e.kind == MKWVK_UI_EVENT_OPEN) {   /* (on anything but a debug page: not an event) */
            taken[i].e.kind = 0;
            continue;
        }
        if (!mt || (mt->surface != SURF_WINDOW && mt->surface != SURF_DEBUG)) continue;
        if (taken[i].e.kind == MKWVK_UI_EVENT_CLOSE) {
            if (mt->closed) taken[i].e.kind = 0;   /* (closed already: one notice) */
            mt->closed = 1, dirty = 1;
        } else if (mt->closed && taken[i].e.kind != MKWVK_UI_EVENT_LAYOUT) {
            taken[i].e.kind = 0;   /* (from a window closed by then: dropped) */
        }
    }
    /* a Canvas's pointer moves: only the last of a frame for each node (the renderer sends at most 30 a second; a frame
       that waited gets one) */
    for (int i = 0; i < n; i++)
        if (taken[i].e.kind == MKWVK_UI_EVENT_POINTER && taken[i].text && !strcmp(taken[i].text, "move"))
            for (int j = i + 1; j < n; j++)
                if (taken[j].e.kind == MKWVK_UI_EVENT_POINTER && taken[j].e.mod == taken[i].e.mod &&
                    taken[j].e.node == taken[i].e.node) {
                    if (taken[j].text && !strcmp(taken[j].text, "move")) taken[i].e.kind = 0;
                    break;   /* (a down, up or leave between keeps the move before it) */
                }
    /* each mod's events, in load order, in the order they came */
    ModUiEvent evs[MODUI_EVENTS];
    for (int r = 0; r < modrt_nrunning; r++) {
        ModRt *m = modrt_running[r];
        ModUi *u = m->ui;
        if (!u || m->stopped || !u->sink) continue;
        int k = 0;
        for (int i = 0; i < n; i++)
            if (taken[i].e.mod == u->serial && taken[i].e.kind) {
                const MkwVkUiEvent *e = &taken[i].e;
                evs[k++] = (ModUiEvent){e->node, e->kind, e->value_kind, e->a, e->b, taken[i].text ? taken[i].text : "",
                                        taken[i].text ? e->text_len : 0};
            }
        if (k) u->sink(m, evs, k, u->sink_user);
    }
    for (int i = 0; i < n; i++) free(taken[i].text);
}

/* ---- the snapshot ---- */

/* A snapshot's block: the header the host needs, then the snapshot and everything it points at */
typedef struct SnapBlock {
    struct SnapBlock *next;   /* (on the stack of the ones the renderer let go) */
    ModUiImage **images;      /* its images' pixels and its canvases' draw lists, held for it (snap_free lets them go) */
    UiDraw **draws;
    int nimages, ndraws;
    MkwVkUiSnapshot s;
} SnapBlock;

/* A snapshot's block freed (the main thread's): what it held let go */
static void snap_free(SnapBlock *blk) {
    if (!blk) return;
    for (int i = 0; i < blk->nimages; i++) modui_image_snap_drop(blk->images[i]);
    for (int i = 0; i < blk->ndraws; i++) draw_unref(blk->draws[i]);
    free(blk);
}

static SnapBlock *latest;     /* published, not taken yet (atomic) */
static SnapBlock *held;       /* the renderer's (its thread only) */
static SnapBlock *retired;    /* let go by the renderer, to free (a lock-free stack: pushed by it, taken whole here) */
static uint64_t snap_serial;
static uint64_t layout_serial;   /* (MkwVkUiSnapshot.layout: one more for each build something but World points changed) */

typedef struct {
    MkwVkUiNode *nodes;
    int nnodes, capnodes;
    MkwVkUiSurface *surfaces;
    int nsurfaces, capsurfaces;
    MkwVkUiMod *mods;
    int nmods;
    char *strs;               /* the strings, each NUL-terminated; a pointer in a node is its offset + 1 until the end */
    size_t nstrs, capstrs;
    size_t *ptrs;             /* the options' arrays: string offsets + 1 */
    int nptrs, capptrs;
    ModUiImage **images;      /* the images its nodes name, each once (modui_image_snap_slot: its index) */
    int nimages, capimages;
    UiDraw **draws;           /* the canvases' draw lists */
    int ndraws, capdraws;
    int failed;
} Build;

static void *grow(void *p, int *cap, int need, size_t each, int *failed) {
    if (need <= *cap) return p;
    int cap2 = *cap ? *cap : 64;
    while (cap2 < need) cap2 *= 2;
    void *g = realloc(p, each * (size_t)cap2);
    if (!g) {
        *failed = 1;
        return p;
    }
    *cap = cap2;
    return g;
}

/* A string into the pool: its offset + 1 as a pointer (NULL stays NULL) */
/* A mod as the player reads it: its manifest's name, its id when it names none (or in tests, with no manifest) */
static const char *ui_mod_name(const ModRt *m) { return m->man && m->man->name && *m->man->name ? m->man->name : m->id; }

static const char *pool(Build *bd, const char *s, size_t n) {
    if (!s) return NULL;
    if (bd->nstrs + n + 1 > bd->capstrs) {
        size_t cap = bd->capstrs ? bd->capstrs : 4096;
        while (cap < bd->nstrs + n + 1) cap *= 2;
        char *g = (char *)realloc(bd->strs, cap);
        if (!g) {
            bd->failed = 1;
            return NULL;
        }
        bd->strs = g, bd->capstrs = cap;
    }
    const size_t at = bd->nstrs;
    memcpy(bd->strs + at, s, n);
    bd->strs[at + n] = 0;
    bd->nstrs += n + 1;
    return (const char *)(uintptr_t)(at + 1);
}

static void told_deep(void) {
    static int told;
    if (!told++) hos_log_at(MODRT_LOG_WARN, "script runtime: the mods' UI, composed through slots, is deeper than %d: the "
                            "deeper part is not shown", MODUI_DEPTH);
}

/* An image into the snapshot's list, once: its index there, or -1 */
static int snap_image(Build *bd, ModUiImage *img) {
    int *at = modui_image_snap_slot(img, snap_serial);
    if (*at >= 0) return *at;
    bd->images = (ModUiImage **)grow(bd->images, &bd->capimages, bd->nimages + 1, sizeof *bd->images, &bd->failed);
    if (bd->failed) return -1;
    bd->images[bd->nimages] = img;
    return *at = bd->nimages++;
}

/* Node i of u's tree, and its subtree, into the snapshot under parent: its index, or -1 when it is not shown */
static int mount_permitted(const ModUi *u, const UiMount *mt);
static int emit(Build *bd, ModUi *u, int32_t i, int parent, int depth) {
    if (depth > MODUI_DEPTH) {
        told_deep();
        return -1;
    }
    bd->nodes = (MkwVkUiNode *)grow(bd->nodes, &bd->capnodes, bd->nnodes + 1, sizeof *bd->nodes, &bd->failed);
    if (bd->failed) return -1;
    const UiNode *nd = &u->nodes[i];
    const UiProps *p = nd->props;
    const int at = bd->nnodes++;
    MkwVkUiNode out = p ? p->n : (MkwVkUiNode){0};
    out.id = nd->id, out.type = nd->type, out.mod = (uint16_t)u->snap_mod;
    out.parent = parent, out.first = out.next = -1;
    if (nd->slot) out.flags |= MKWVK_UI_FLAG_SLOT;
    out.text = NULL, out.text_len = 0;
    out.label = out.title = out.placeholder = out.help = out.unit = out.focus_key = out.key = out.src = NULL;
    out.options = NULL, out.noptions = 0;
    out.image = -1, out.draw = NULL;
    if (p && p->image) out.image = snap_image(bd, p->image);
    if (nd->draw) {   /* (the list itself, and every image it names in the snapshot's list) */
        bd->draws = (UiDraw **)grow(bd->draws, &bd->capdraws, bd->ndraws + 1, sizeof *bd->draws, &bd->failed);
        if (bd->failed) return -1;
        bd->draws[bd->ndraws++] = nd->draw;
        out.draw = &nd->draw->list;
        for (int k = 0; k < nd->draw->nimages; k++) snap_image(bd, nd->draw->images[k]);
    }
    if (bd->failed) return -1;
    if (nd->type == MKWVK_UI_TEXT) out.text = pool(bd, nd->text ? nd->text : "", nd->text_len), out.text_len = nd->text_len;
    if (p) {
        if (nd->type == MKWVK_UI_TEXT_INPUT || nd->type == MKWVK_UI_KEYBIND)
            out.text = pool(bd, p->s[S_VALUE] ? p->s[S_VALUE] : "", p->slen[S_VALUE]), out.text_len = p->slen[S_VALUE];
        out.label = pool(bd, p->s[S_LABEL], p->slen[S_LABEL]);
        out.title = pool(bd, p->s[S_TITLE], p->slen[S_TITLE]);
        out.placeholder = pool(bd, p->s[S_PLACEHOLDER], p->slen[S_PLACEHOLDER]);
        out.help = pool(bd, p->s[S_HELP], p->slen[S_HELP]);
        out.unit = pool(bd, p->s[S_UNIT], p->slen[S_UNIT]);
        out.focus_key = pool(bd, p->s[S_FOCUS_KEY], p->slen[S_FOCUS_KEY]);
        out.key = pool(bd, p->s[S_KEY], p->slen[S_KEY]);
        out.src = pool(bd, p->s[S_SRC], p->slen[S_SRC]);
        if (p->noptions) {
            bd->ptrs = (size_t *)grow(bd->ptrs, &bd->capptrs, bd->nptrs + p->noptions, sizeof *bd->ptrs, &bd->failed);
            if (bd->failed) return -1;
            out.options = (const char *const *)(uintptr_t)(bd->nptrs + 1);
            out.noptions = p->noptions;
            for (int k = 0; k < p->noptions; k++)
                bd->ptrs[bd->nptrs++] = (size_t)(uintptr_t)pool(bd, p->options[k], strlen(p->options[k]));
        }
    }
    bd->nodes[at] = out;
    int prev = -1;
    for (int32_t c = nd->first; c >= 0; c = u->nodes[c].next) {
        const int k = emit(bd, u, c, at, depth + 1);
        if (k < 0) continue;
        if (prev < 0) bd->nodes[at].first = k;
        else bd->nodes[prev].next = k;
        prev = k;
    }
    if (nd->slot) {   /* the roots other mods (or this one) mounted into it, in load order, then in the order mounted */
        for (int r = 0; r < modrt_nrunning; r++) {
            ModUi *f = modrt_running[r]->ui;
            if (!f || f->snap_mod < 0) continue;
            for (;;) {   /* (the fills of this mod's in mount order: the oldest not yet emitted, each time) */
                UiMount *best = NULL;
                for (int j = 0; j < MOUNTS; j++) {
                    UiMount *mt = &f->mounts[j];
                    if (mt->node < 0 || mt->surface != SURF_SLOT || mt->emitting || mt->closed || !mount_permitted(f, mt)) continue;
                    if (strcmp(mt->owner, u->m->id) || strcmp(mt->slot, nd->slot)) continue;
                    if (f->nodes[mt->node].snap == (int32_t)snap_serial) continue;   /* (emitted already) */
                    if (!best || mt->order < best->order) best = mt;
                }
                if (!best) break;
                best->emitting = 1;
                f->nodes[best->node].snap = (int32_t)snap_serial;
                const int k = emit(bd, f, best->node, at, depth + 1);
                best->emitting = 0;
                if (k < 0) continue;
                if (prev < 0) bd->nodes[at].first = k;
                else bd->nodes[prev].next = k;
                prev = k;
            }
        }
    }
    return at;
}

/* A mount the mod still holds the permission of (its surface's; a slot fill: any of the three): one the player took back is
   not drawn from the next snapshot, as if unmounted, while the mod's tree stays as its reconciler has it (it hears
   permissions.changed, and a mount() now throws PermissionError) */
static int mount_permitted(const ModUi *u, const UiMount *mt) {
    const lsapi_perm_bits g = u->m ? u->m->granted : 0;
    if (mt->surface == SURF_HUD || mt->surface == SURF_WORLD) return g >> LSAPI_PERM_UI_HUD & 1u;
    if (mt->surface == SURF_WINDOW) return g >> LSAPI_PERM_UI_WINDOW & 1u;
    if (mt->surface == SURF_SETTINGS || mt->surface == SURF_DEBUG) return g >> LSAPI_PERM_UI_SETTINGS & 1u;
    return (g >> LSAPI_PERM_UI_HUD | g >> LSAPI_PERM_UI_WINDOW | g >> LSAPI_PERM_UI_SETTINGS) & 1u;
}

void modui_permissions_changed(void) { dirty = 1; }

static void surfaces_of(Build *bd, int kind) {
    for (int r = 0; r < modrt_nrunning; r++) {
        ModUi *u = modrt_running[r]->ui;
        if (!u || u->snap_mod < 0) continue;
        uint64_t after = 0;
        for (;;) {   /* (this mod's mounts of the kind, in the order mounted) */
            UiMount *mt = NULL;
            for (int j = 0; j < MOUNTS; j++) {
                UiMount *c = &u->mounts[j];
                if (c->node >= 0 && c->surface == kind && c->order > after && (!mt || c->order < mt->order)) mt = c;
            }
            if (!mt) break;
            after = mt->order;
            if ((mt->closed && kind != SURF_DEBUG) || !mount_permitted(u, mt)) continue;
            if (kind == SURF_HUD && game_hud_hidden && !mt->shown_alone) continue;   /* (hideWithGame: with the game's) */
            /* (a closed debug page: listed, for the Mods tab's Debug line and its key, with nothing of its tree) */
            int root = -1;
            if (!mt->closed) {
                mt->emitting = 1;
                root = emit(bd, u, mt->node, -1, 1);
                mt->emitting = 0;
                if (root < 0) continue;
            }
            bd->surfaces = (MkwVkUiSurface *)grow(bd->surfaces, &bd->capsurfaces, bd->nsurfaces + 1, sizeof *bd->surfaces,
                                                   &bd->failed);
            if (bd->failed) return;
            const UiProps *p = u->nodes[mt->node].props;
            const int hud_el = u->nodes[mt->node].type == MKWVK_UI_HUD && p;
            MkwVkUiSurface s = {0};
            s.kind = (uint8_t)kind;
            s.mod = (uint16_t)u->snap_mod;
            s.root = root;
            s.focus = mt->focus;
            s.opened = mt->opened;
            s.node = u->nodes[mt->node].id;
            if (kind == SURF_HUD) {
                s.region = mt->has_region ? mt->region : hud_el && (p->has >> P_REGION & 1) ? p->region : MKWVK_UI_REGION_TOP_LEFT;
                s.anchor = mt->has_anchor ? mt->anchor : hud_el && (p->has >> P_ANCHOR & 1) ? p->anchor : MKWVK_UI_ALIGN_DEFAULT;
                s.margin = mt->has_margin ? mt->margin : hud_el && (p->has >> P_MARGIN & 1) ? p->margin : 32.0f;
            }
            if (kind == SURF_WORLD) {
                s.fx = mt->fx, s.fy = mt->fy, s.depth = mt->depth, s.alpha = mt->alpha;
                s.visible = mt->visible;
                s.metres_px = mt->metres_px;
                memcpy(s.point, mt->point, sizeof s.point);
                const int world_el = u->nodes[mt->node].type == MKWVK_UI_WORLD && p;
                s.billboard = world_el && p->billboard;
                s.metres = world_el && (p->has >> P_METRES & 1) ? p->metres : 0.0f;
                s.occlude = mt->has_occlude ? mt->occlude
                          : world_el && (p->has >> P_OCCLUDE & 1) ? p->occlude : MKWVK_UI_OCCLUDE_HIDE;
            }
            if (kind == SURF_WINDOW) {
                const char *title = mt->title ? mt->title : p && p->s[S_TITLE] ? p->s[S_TITLE] : "";
                s.key = pool(bd, mt->key, strlen(mt->key));
                s.title = pool(bd, title, strlen(title));
                const int win_el = u->nodes[mt->node].type == MKWVK_UI_WINDOW && p;
                s.placed = (uint8_t)(win_el ? ((p->has >> P_X & 1) ? MKWVK_UI_PLACED_X : 0) |
                                              ((p->has >> P_Y & 1) ? MKWVK_UI_PLACED_Y : 0) : 0);
                s.x = win_el ? p->x : 0, s.y = win_el ? p->y : 0;
                s.resizable = (uint8_t)(win_el && p->resizable);
                s.fullscreen = (uint8_t)(win_el && p->fullscreen);
                /* (a fullscreen window's width and height props unused: the renderer lays it out at the screen's) */
                if (s.fullscreen) bd->nodes[root].flags &= ~(uint32_t)(MKWVK_UI_FLAG_HAS_WIDTH | MKWVK_UI_FLAG_HAS_HEIGHT);
            }
            if (kind == SURF_DEBUG) {   /* (open: a fullscreen window with the focus, its title the DebugPage's) */
                const char *title = p && p->s[S_TITLE] ? p->s[S_TITLE] : "";
                s.title = pool(bd, title, strlen(title));
                s.key = pool(bd, MKWVK_UI_DEBUG_KEY, strlen(MKWVK_UI_DEBUG_KEY));
                s.fullscreen = 1, s.focus = 1;
                if (root >= 0) bd->nodes[root].flags &= ~(uint32_t)(MKWVK_UI_FLAG_HAS_WIDTH | MKWVK_UI_FLAG_HAS_HEIGHT);
            }
            bd->surfaces[bd->nsurfaces++] = s;
        }
    }
}

/* ---- World roots: where each is this frame ---- */

/* The share of a World root's maxDistance it fades out over, when it gives no fade */
#define WORLD_FADE_SHARE 0.2f

/* Each running mod's World roots placed for this frame, at the acquire phase on the main thread: the point (its at, an
   actor's position as the actor service read it this frame, plus its offset) through the view the game recorded
   (camera.c modrt_camera_project), never anything the renderer reads from the game. Hidden behind the camera, off the
   picture (with a margin: the root is drawn above its point), beyond maxDistance, its actor gone, or with no gameplay
   view. 1 when any of them is shown otherwise than in the last snapshot.

   While any World root exists, a line once a second says how many there are, how many are shown, and why the others are
   not (the first reason of each: its actor gone, no gameplay view, behind the camera, off the picture, too far or faded
   out, or placed but behind the scene's depth as the renderer last said: MKWVK_UI_EVENT_OCCLUDED, a frame or more late,
   whether its occlude hides it or only dims it): what a run where labels do not appear needs to say where they went */
#define WORLD_LOG_NS 1000000000LL
static int world_resolve(void) {
    static const double zero[3] = {0, 0, 0};
    static int64_t log_next;
    int changed = 0;
    int roots = 0, shown = 0, behind = 0, off = 0, distant = 0, gone = 0, no_view = 0, occluded = 0;
    for (int r = 0; r < modrt_nrunning; r++) {
        ModRt *m = modrt_running[r];
        ModUi *u = m->ui;
        if (!u || m->stopped) continue;
        for (int j = 0; j < MOUNTS; j++) {
            UiMount *mt = &u->mounts[j];
            if (mt->node < 0 || mt->surface != SURF_WORLD) continue;
            const UiProps *p = u->nodes[mt->node].props;
            const int el = u->nodes[mt->node].type == MKWVK_UI_WORLD && p;
            const WorldAt at = mt->has_at ? mt->at : el ? p->at : (WorldAt){0};
            const double *off = mt->has_offset ? mt->offset : el && (p->has >> P_OFFSET & 1) ? p->offset : zero;
            const float far = mt->has_max ? mt->max_distance
                            : el && (p->has >> P_MAX_DISTANCE & 1) ? p->max_distance : WORLD_DISTANCE;
            const float fade = mt->has_fade ? mt->fade : el && (p->has >> P_FADE & 1) ? p->fade : far * WORLD_FADE_SHARE;
            double w[3] = {0, 0, 0};
            int have = 0;
            if (at.kind == AT_POINT) memcpy(w, at.p, sizeof w), have = 1;
            else if (at.kind == AT_ACTOR) have = modrt_actor_position(at.id, at.gen, w);
            float fx = 0, fy = 0, depth = 0, alpha = 0, metres_px = 0;
            const float metres = el && (p->has >> P_METRES & 1) ? p->metres : 0.0f;
            uint8_t vis = 0;
            ModRtProjected pr;
            roots++;
            if (!have) gone++;
            else {
                for (int k = 0; k < 3; k++) w[k] += off[k];
                if (!modrt_camera_project(w, &pr)) no_view++;
                else if (!pr.in_front) behind++;
                else if (!(pr.fx >= -0.1 && pr.fx <= 1.1 && pr.fy >= -0.1 && pr.fy <= 1.2)) off++;
                else if (!(pr.distance <= far)) distant++;
                else {
                    fx = (float)pr.fx, fy = (float)pr.fy, depth = (float)pr.depth;
                    if (metres > 0) metres_px = (float)(metres * pr.px_per_metre);   /* (sized in the world: smaller far away) */
                    alpha = fade > 0 ? (float)fmin(1.0, (far - pr.distance) / fade) : 1.0f;
                    vis = alpha > 0.004f;
                    if (!vis) distant++;   /* (faded out: at its maxDistance) */
                    else if (mt->occluded) occluded++;   /* (placed, and the renderer said its point is behind the scene) */
                    else shown++;
                }
            }
            if (!vis) fx = fy = depth = alpha = metres_px = 0;
            for (int k = 0; k < 3; k++) mt->point[k] = vis ? (float)w[k] : 0.0f;   /* (occlude "depth": where it stands) */
            if (vis != mt->visible || fabsf(fx - mt->fx) > 1e-5f || fabsf(fy - mt->fy) > 1e-5f || fabsf(alpha - mt->alpha) > 0.004f ||
                fabsf(depth - mt->depth) > 0.01f || fabsf(metres_px - mt->metres_px) > 0.25f)
                changed = 1;
            mt->fx = fx, mt->fy = fy, mt->depth = depth, mt->alpha = alpha, mt->visible = vis, mt->metres_px = metres_px;
        }
    }
    if (roots) {
        const int64_t now = hos_now_ns();
        if (!log_next || now >= log_next) {
            log_next = now + WORLD_LOG_NS;
            if (!log_next) log_next = 1;   /* (0 is "never said") */
            hos_log_at(MODRT_LOG_INFO, "mods: world: %d roots, %d visible; hidden: %d behind, %d off screen, %d far, %d gone, "
                       "%d no view, %d occluded (the view: %s)", roots, shown, behind, off, distant, gone, no_view, occluded,
                       roots > gone ? modrt_camera_view_said() : "not needed: every actor is gone");
        }
    } else log_next = 0;   /* (the next World root is said at once) */
    return changed;
}

static void free_retired(void) {
    SnapBlock *r = __atomic_exchange_n(&retired, NULL, __ATOMIC_ACQUIRE);
    while (r) {
        SnapBlock *next = r->next;
        snap_free(r);
        r = next;
    }
}

/* The block of a build: the snapshot, its nodes, surfaces, mods, the options' arrays and the strings, every pointer made
   real. NULL when out of memory */
static SnapBlock *finish(Build *bd) {
    const size_t nodes = sizeof(MkwVkUiNode) * (size_t)bd->nnodes, surfaces = sizeof(MkwVkUiSurface) * (size_t)bd->nsurfaces,
                 mods = sizeof(MkwVkUiMod) * (size_t)bd->nmods, ptrs = sizeof(const char *) * (size_t)bd->nptrs,
                 images = sizeof(MkwVkUiImage) * (size_t)bd->nimages, held = sizeof(ModUiImage *) * (size_t)bd->nimages,
                 draws = sizeof(UiDraw *) * (size_t)bd->ndraws;
    SnapBlock *blk = (SnapBlock *)malloc(sizeof *blk + images + held + draws + nodes + surfaces + mods + ptrs + bd->nstrs);
    if (!blk) return NULL;
    char *at = (char *)(blk + 1);
    /* (the images and draw lists first, where their alignment is the block's) */
    MkwVkUiImage *im = (MkwVkUiImage *)at;
    at += images;
    blk->images = (ModUiImage **)at;
    at += held;
    blk->draws = (UiDraw **)at;
    at += draws;
    blk->nimages = bd->nimages, blk->ndraws = bd->ndraws;
    for (int i = 0; i < bd->nimages; i++) {
        modui_image_view(bd->images[i], &im[i]);
        modui_image_snap_hold(bd->images[i]);
        blk->images[i] = bd->images[i];
    }
    for (int i = 0; i < bd->ndraws; i++) bd->draws[i]->refs++, blk->draws[i] = bd->draws[i];
    MkwVkUiNode *n = (MkwVkUiNode *)at;
    at += nodes;
    MkwVkUiSurface *s = (MkwVkUiSurface *)at;
    at += surfaces;
    MkwVkUiMod *md = (MkwVkUiMod *)at;
    at += mods;
    const char **pa = (const char **)at;
    at += ptrs;
    char *strs = at;
    if (bd->nstrs) memcpy(strs, bd->strs, bd->nstrs);
#define REAL(p) ((p) ? strs + ((uintptr_t)(p) - 1) : NULL)
    for (int i = 0; i < bd->nptrs; i++) pa[i] = bd->ptrs[i] ? strs + (bd->ptrs[i] - 1) : NULL;
    for (int i = 0; i < bd->nnodes; i++) {
        n[i] = bd->nodes[i];
        n[i].text = REAL(n[i].text), n[i].label = REAL(n[i].label), n[i].title = REAL(n[i].title);
        n[i].placeholder = REAL(n[i].placeholder), n[i].help = REAL(n[i].help), n[i].unit = REAL(n[i].unit);
        n[i].focus_key = REAL(n[i].focus_key), n[i].key = REAL(n[i].key), n[i].src = REAL(n[i].src);
        n[i].options = n[i].options ? pa + ((uintptr_t)n[i].options - 1) : NULL;
    }
    for (int i = 0; i < bd->nsurfaces; i++) {
        s[i] = bd->surfaces[i];
        s[i].key = REAL(s[i].key), s[i].title = REAL(s[i].title);
    }
    for (int i = 0; i < bd->nmods; i++)
        md[i].serial = bd->mods[i].serial, md[i].id = REAL(bd->mods[i].id), md[i].name = REAL(bd->mods[i].name);
#undef REAL
    blk->next = NULL;
    blk->s.version = MKWVK_UI_SNAPSHOT_VERSION;
    blk->s.nnodes = (uint32_t)bd->nnodes, blk->s.nsurfaces = (uint32_t)bd->nsurfaces, blk->s.nmods = (uint32_t)bd->nmods;
    blk->s.serial = snap_serial;
    blk->s.layout = layout_serial;
    blk->s.nodes = n, blk->s.surfaces = s, blk->s.mods = md;
    blk->s.nimages = (uint32_t)bd->nimages, blk->s.images = im;
    return blk;
}

/* Whether the game hides its HUD now, read only while some running mod has a HUD root that hides with it (hideWithGame,
   the default): with none, nothing of the game is read (parity gate 5). 1 when that changed what the snapshot shows */
static int game_hud_follow(void) {
    int any = 0;
    for (int r = 0; r < modrt_nrunning && !any; r++) {
        const ModUi *u = modrt_running[r]->ui;
        for (int j = 0; u && j < MOUNTS && !any; j++)
            any = u->mounts[j].node >= 0 && u->mounts[j].surface == SURF_HUD && !u->mounts[j].shown_alone;
    }
    const int hidden = any && !modrt_game_hud_shown();
    if (hidden == game_hud_hidden) return 0;
    game_hud_hidden = hidden;
    return 1;
}

void modui_frame_end(void) {
    free_retired();
    if (modui_images_frame()) dirty = 1;   /* (an image decoded or failed: shown from the next snapshot) */
    if (game_hud_follow()) dirty = 1;      /* (the game hid or showed its HUD: the HUD roots that follow it) */
    /* (World roots move with the camera and their actors: a snapshot each frame one is shown otherwise, its trees as the
       last one's when nothing else changed, MkwVkUiSnapshot.layout the same) */
    const int moved = world_resolve();
    if (!dirty && !moved) return;
    const int64_t t0 = hos_now_ns();
    if (dirty) layout_serial++;
    dirty = 0;
    snap_serial++;
    Build bd;
    memset(&bd, 0, sizeof bd);
    /* the mods in load order: the running ones with a UI */
    bd.mods = (MkwVkUiMod *)calloc((size_t)(modrt_nrunning ? modrt_nrunning : 1), sizeof *bd.mods);
    if (!bd.mods) bd.failed = 1;
    for (int i = 0; i < nuis; i++) uis[i]->snap_mod = -1;
    for (int r = 0; r < modrt_nrunning && !bd.failed; r++) {
        ModRt *m = modrt_running[r];
        if (!m->ui || m->stopped) continue;
        m->ui->snap_mod = bd.nmods;
        bd.mods[bd.nmods].serial = m->ui->serial;
        bd.mods[bd.nmods].id = pool(&bd, m->id, strlen(m->id));
        /* (its name for its windows' title bars: its manifest's, or its id; with the id after it, "Name (owner/name)", when
           another mod with a UI has the same name, so the two can be told apart) */
        const char *name = ui_mod_name(m);
        char both[320];
        for (int o = 0; name != m->id && o < modrt_nrunning; o++) {
            const ModRt *other = modrt_running[o];
            if (other == m || !other->ui || other->stopped || strcmp(ui_mod_name(other), name)) continue;
            snprintf(both, sizeof both, "%s (%s)", name, m->id);
            name = both;
            break;
        }
        bd.mods[bd.nmods].name = pool(&bd, name, strlen(name));
        bd.nmods++;
    }
    if (!bd.failed) surfaces_of(&bd, SURF_WORLD);
    if (!bd.failed) surfaces_of(&bd, SURF_HUD);
    if (!bd.failed) surfaces_of(&bd, SURF_WINDOW);
    if (!bd.failed) surfaces_of(&bd, SURF_SETTINGS);
    if (!bd.failed) surfaces_of(&bd, SURF_DEBUG);
    SnapBlock *blk = bd.failed ? NULL : finish(&bd);
    free(bd.nodes), free(bd.surfaces), free(bd.mods), free(bd.strs), free(bd.ptrs), free(bd.images), free(bd.draws);
    if (!blk) {
        dirty = 1;   /* (tried again next frame) */
        static int told;
        if (!told++) hos_log_at(MODRT_LOG_WARN, "script runtime: the mods' UI could not be put together (out of memory)");
        return;
    }
    SnapBlock *old = __atomic_exchange_n(&latest, blk, __ATOMIC_ACQ_REL);
    snap_free(old);   /* (published and never taken: the renderer never saw it) */
    snap_cost.snapshots++, snap_cost.snapshot_nodes += blk->s.nnodes, snap_cost.snapshot_ns += hos_now_ns() - t0;
}

// doc: docs/dev/reference/architecture.md#mod-ui-in-the-renderer (rule 1: one immutable snapshot, handed over by a pointer)
const MkwVkUiSnapshot *modui_host_snapshot(void) {
    if (__atomic_load_n(&latest, __ATOMIC_RELAXED)) {
        SnapBlock *n = __atomic_exchange_n(&latest, NULL, __ATOMIC_ACQUIRE);
        if (n) {
            if (held) {   /* (let go: pushed for the main thread to free) */
                SnapBlock *top = __atomic_load_n(&retired, __ATOMIC_RELAXED);
                do held->next = top;
                while (!__atomic_compare_exchange_n(&retired, &top, held, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
            }
            held = n;
        }
    }
    return held ? &held->s : NULL;
}

/* ---- the script's side ---- */

#ifndef MODUI_NO_JS

static JSValue js_commit(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    if (!m || m->stopped) return JS_FALSE;
    const int64_t t0 = hos_now_ns();
    JSValue text = argc < 1 ? JS_UNDEFINED
                 : JS_IsString(argv[0]) ? JS_DupValue(cx, argv[0]) : JS_JSONStringify(cx, argv[0], JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(text)) return text;   /* (the script's own error: a getter threw, a cycle) */
    size_t len = 0;
    const char *s = JS_IsString(text) ? JS_ToCStringLen(cx, &len, text) : NULL;
    JS_FreeValue(cx, text);
    const int64_t t1 = hos_now_ns();
    if (!s) {
        if (JS_HasException(cx)) return JS_EXCEPTION;
        return JS_ThrowTypeError(cx, "longshot/ui commit: ops are an array of ops");
    }
    char why[320];
    const int ok = modui_commit_json(m, s, len, why, sizeof why);
    JS_FreeCString(cx, s);
    if (m->ui) m->ui->cost.stringify_ns += t1 - t0;
    modrt_cost_host(m, "longshot/ui commit", hos_now_ns() - t0);   /* (the slow-callback warning's: ModRtCost) */
    return JS_NewBool(cx, ok);
}

/* onEvents's sink: the frame's events to the mod's function, as [[nodeId, eventName, payload], ...] */
static void js_sink(ModRt *m, const ModUiEvent *evs, int n, void *user) {
    (void)user;
    ModUi *u = m->ui;
    if (!u || !JS_IsFunction(m->cx, u->js_events)) return;
    JSContext *cx = m->cx;
    JS_UpdateStackTop(m->rt);
    JSValue list = JS_NewArray(cx);
    for (int i = 0; i < n && !JS_IsException(list); i++) {
        const ModUiEvent *e = &evs[i];
        JSValue one = JS_NewArray(cx), payload = JS_NULL;
        switch (e->value_kind) {
        case MKWVK_UI_VALUE_NUMBER: payload = JS_NewFloat64(cx, e->a); break;
        case MKWVK_UI_VALUE_BOOL: payload = JS_NewBool(cx, e->a != 0); break;
        case MKWVK_UI_VALUE_TEXT: payload = JS_NewStringLen(cx, e->text, e->text_len); break;
        case MKWVK_UI_VALUE_SIZE:
            payload = JS_NewObject(cx);
            if (!JS_IsException(payload)) {
                JS_DefinePropertyValueStr(cx, payload, "width", JS_NewFloat64(cx, e->a), JS_PROP_C_W_E);
                JS_DefinePropertyValueStr(cx, payload, "height", JS_NewFloat64(cx, e->b), JS_PROP_C_W_E);
            }
            break;
        case MKWVK_UI_VALUE_POINT:     /* (a window's move: { x, y }) */
        case MKWVK_UI_VALUE_POINTER:   /* (a Canvas's pointer: { x, y, kind }, its kind the event's text) */
            payload = JS_NewObject(cx);
            if (!JS_IsException(payload)) {
                JS_DefinePropertyValueStr(cx, payload, "x", JS_NewFloat64(cx, e->a), JS_PROP_C_W_E);
                JS_DefinePropertyValueStr(cx, payload, "y", JS_NewFloat64(cx, e->b), JS_PROP_C_W_E);
                if (e->value_kind == MKWVK_UI_VALUE_POINTER)
                    JS_DefinePropertyValueStr(cx, payload, "kind", JS_NewStringLen(cx, e->text, e->text_len), JS_PROP_C_W_E);
            }
            break;
        }
        /* (each Define takes its value, whether it succeeds or not: payload and one are freed by it once passed, and here
           when a step before it failed) */
        int ok = !JS_IsException(one) && !JS_IsException(payload) &&
                 JS_DefinePropertyValueUint32(cx, one, 0, JS_NewInt64(cx, e->node), JS_PROP_C_W_E) >= 0 &&
                 JS_DefinePropertyValueUint32(cx, one, 1, JS_NewString(cx, modui_event_name(e->kind)), JS_PROP_C_W_E) >= 0;
        if (ok) ok = JS_DefinePropertyValueUint32(cx, one, 2, payload, JS_PROP_C_W_E) >= 0;
        else JS_FreeValue(cx, payload);
        if (ok) ok = JS_DefinePropertyValueUint32(cx, list, (uint32_t)i, one, JS_PROP_C_W_E) >= 0;
        else JS_FreeValue(cx, one);
        if (!ok) {
            JS_FreeValue(cx, list);
            list = JS_EXCEPTION;
        }
    }
    if (JS_IsException(list)) {
        JS_FreeValue(cx, JS_GetException(cx));
        modrt_fault(m, "longshot/ui events", "its events could not be made: out of memory");
        return;
    }
    JSValue fn = JS_DupValue(cx, u->js_events);   /* (the call may replace it) */
    modrt_call(m, fn, 1, &list, "longshot/ui events", MODRT_CALLBACK_NS);
    JS_FreeValue(cx, fn);
    JS_FreeValue(cx, list);
}

static JSValue js_on_events(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    if (!m) return JS_UNDEFINED;
    if (argc < 1 || !(JS_IsFunction(cx, argv[0]) || JS_IsNull(argv[0])))
        return JS_ThrowTypeError(cx, "longshot/ui onEvents: a function (or null)");
    ModUi *u = m->ui ? m->ui : ui_new(m);
    if (!u) return JS_ThrowOutOfMemory(cx);
    JS_FreeValue(cx, u->js_events);
    u->js_events = JS_IsNull(argv[0]) ? JS_UNDEFINED : JS_DupValue(cx, argv[0]);
    u->sink = JS_IsNull(argv[0]) ? NULL : js_sink;
    return JS_UNDEFINED;
}

static JSValue js_request_flush(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    if (!m || m->stopped) return JS_UNDEFINED;
    if (argc < 1 || !JS_IsFunction(cx, argv[0])) return JS_ThrowTypeError(cx, "longshot/ui requestFlush: a function");
    ModUi *u = m->ui ? m->ui : ui_new(m);
    if (!u) return JS_ThrowOutOfMemory(cx);
    JS_FreeValue(cx, u->js_flush);   /* (asked again this frame: the newest function, still called once) */
    u->js_flush = JS_DupValue(cx, argv[0]);
    return JS_UNDEFINED;
}

void modui_update_end(void) {
    /* in load order; each mod's function is taken before it is called, so a request made during the call is the next
       frame's (modrt_running does not change here: a mod a fault stops is reaped after, in modrt_reap) */
    for (int r = 0; r < modrt_nrunning; r++) {
        ModRt *m = modrt_running[r];
        ModUi *u = m->ui;
        if (!u || JS_IsUndefined(u->js_flush)) continue;
        JSValue fn = u->js_flush;
        u->js_flush = JS_UNDEFINED;
        if (!m->stopped && m->cx) {
            JS_UpdateStackTop(m->rt);
            /* (the first flush renders every tree the mod mounted as it started, the reconciler's code running for the
               first time: it is part of the mod's start, as its entry module is. It may take MODUI_FIRST_FLUSH_NS, and
               its time is not the frame's (MODRT_MOD_FRAME_FAULT_NS); assets/modding/docs/ui.md "Budgets") */
            const int first = !u->flushed;
            u->flushed = 1;
            u->commit_ns = 0, u->commit_ops = 0, u->commit_bytes = 0;
            const int64_t before = m->frame_ns, t0 = hos_now_ns();
            modrt_call(m, fn, 0, NULL, "longshot/ui flush", first ? MODUI_FIRST_FLUSH_NS : MODRT_CALLBACK_NS);
            const int64_t took = hos_now_ns() - t0;
            if (first) {
                m->frame_ns = before;
                if (took > 2000000 && m->ui)
                    hos_log_at(MODRT_LOG_INFO, "script runtime: %s: its first UI render took %.1f ms: %.1f ms applying %d "
                               "ops (%zu bytes), the rest its script and the reconciler's", m->id, (double)took / 1e6,
                               (double)m->ui->commit_ns / 1e6, m->ui->commit_ops, m->ui->commit_bytes);
            }
        }
        JS_FreeValue(m->cx, fn);
    }
}

/* project(x, y, z): longshot/ui's project(position) (state.read; the reconciler asks first): { x, y, visible, behind, depth } in
   the 1920x1080 virtual space for a point of the world on this frame's view (camera.c modrt_camera_project), or null with
   no gameplay view */
static JSValue js_project(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    if (!m || m->stopped || !(m->granted >> LSAPI_PERM_STATE_READ & 1u)) return JS_NULL;
    double w[3];
    for (int k = 0; k < 3; k++)
        if (argc <= k || JS_ToFloat64(cx, &w[k], argv[k]) < 0) return JS_EXCEPTION;
    ModRtProjected pr;
    if (!modrt_camera_project(w, &pr)) return JS_NULL;
    JSValue o = JS_NewObject(cx);
    if (JS_IsException(o)) return o;
    /* (each Define takes its value: a failed one frees it) */
    if (JS_DefinePropertyValueStr(cx, o, "x", JS_NewFloat64(cx, pr.x), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(cx, o, "y", JS_NewFloat64(cx, pr.y), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(cx, o, "visible", JS_NewBool(cx, pr.on_screen), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(cx, o, "behind", JS_NewBool(cx, !pr.in_front), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueStr(cx, o, "depth", JS_NewFloat64(cx, pr.depth), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(cx, o);
        return JS_EXCEPTION;
    }
    return o;
}

/* actorRef(v): an Actor handle's slot and generation, [id, generation], for a World's at (a handle has no data a script
   reads: only the host knows it); null when v is no Actor handle */
static JSValue js_actor_ref(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = (ModRt *)JS_GetContextOpaque(cx);
    if (!m || argc < 1 || !JS_IsObject(argv[0])) return JS_NULL;
    const lsapi_handle *h = (const lsapi_handle *)JS_GetOpaque(argv[0], m->handle_class);
    if (!h || h->type != LSAPI_HANDLE_ACTOR) return JS_NULL;
    JSValue a = JS_NewArray(cx);
    if (JS_IsException(a)) return a;
    if (JS_DefinePropertyValueUint32(cx, a, 0, JS_NewUint32(cx, h->id), JS_PROP_C_W_E) < 0 ||
        JS_DefinePropertyValueUint32(cx, a, 1, JS_NewUint32(cx, h->generation), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(cx, a);
        return JS_EXCEPTION;
    }
    return a;
}

int modui_js_define(ModRt *m, JSValueConst obj) {
    JSContext *cx = m->cx;
    JSValue commit = JS_NewCFunction(cx, js_commit, "commit", 1);
    if (JS_IsException(commit) || JS_DefinePropertyValueStr(cx, obj, "commit", commit, JS_PROP_ENUMERABLE) < 0) return 0;
    JSValue on = JS_NewCFunction(cx, js_on_events, "onEvents", 1);
    if (JS_IsException(on) || JS_DefinePropertyValueStr(cx, obj, "onEvents", on, JS_PROP_ENUMERABLE) < 0) return 0;
    JSValue flush = JS_NewCFunction(cx, js_request_flush, "requestFlush", 1);
    if (JS_IsException(flush) || JS_DefinePropertyValueStr(cx, obj, "requestFlush", flush, JS_PROP_ENUMERABLE) < 0)
        return 0;
    JSValue project = JS_NewCFunction(cx, js_project, "project", 3);
    if (JS_IsException(project) || JS_DefinePropertyValueStr(cx, obj, "project", project, JS_PROP_ENUMERABLE) < 0) return 0;
    JSValue ref = JS_NewCFunction(cx, js_actor_ref, "actorRef", 1);
    if (JS_IsException(ref) || JS_DefinePropertyValueStr(cx, obj, "actorRef", ref, JS_PROP_ENUMERABLE) < 0) return 0;
    return 1;
}

#else

void modui_update_end(void) {}

#endif

/* A mod's open window (input.c: a pointer capture applies while it has one) */
int modui_window_open(ModRt *m) {
    const ModUi *u = m ? m->ui : NULL;
    for (int i = 0; u && i < MOUNTS; i++)
        if (u->mounts[i].node >= 0 && (u->mounts[i].surface == SURF_WINDOW || u->mounts[i].surface == SURF_DEBUG) &&
            !u->mounts[i].closed)
            return 1;
    return 0;
}
