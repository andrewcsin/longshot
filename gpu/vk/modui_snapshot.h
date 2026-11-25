/* (longshot) Script mods' UI as the renderer sees it (Modding API spec 11; assets/modding/docs/ui-channel.md): one immutable snapshot of every
   mod's mounted trees, composed, built by the host at the acquire phase (host/modapi/ui.c) and handed over through
   MkwVkHost.ui_snapshot (gpu/vk/vk_api.h, version 45); and the events the renderer gives back (MkwVkHost.ui_post).

   A snapshot is one block: its nodes, surfaces, mods and every string they point at live in it, and nothing in it changes once
   it is published. The renderer reads the one ui_snapshot returned until its next call to ui_snapshot, on the thread that
   presents, and never keeps a pointer into it past that call (the host frees it once a newer one has been taken).

   Sizes are in the 1920x1080 virtual space (assets/modding/docs/ui-channel.md "Sizes"); the renderer scales them to the picture. Plain C:
   the host's C and the renderer's C++ both include it. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MKWVK_UI_SNAPSHOT_VERSION 12  /* (12: Compare, ModPage, MKWVK_UI_WANT_RESET and MKWVK_UI_EVENT_RESET, the
                                          MULTILINE, COMMIT_ON_RELEASE, PAD and PASS_INPUT flags, a Slider's options, a
                                          Window's dock in text_align; 2: World roots, MkwVkUiSurface's world fields and MkwVkUiSnapshot.layout;
                                         3: MkwVkUiSurface.occlude and MKWVK_UI_EVENT_OCCLUDED;
                                         4: images, icons and canvases' draw lists;
                                         5: MkwVkUiSurface.billboard and metres_px;
                                         6: a window's place and resizing (MkwVkUiSurface.placed, x, y, resizable), a
                                            fullscreen one (MkwVkUiSurface.fullscreen), and the move, resize and pointer
                                            events;
                                         7: MKWVK_UI_OCCLUDE_DEPTH, MkwVkUiSurface.point and metres;
                                         8: MkwVkUiMod.name;
                                         9: MkwVkUiNode.text_align;
                                         10: a mod's debug page (MKWVK_UI_DEBUG_PAGE, MKWVK_UI_SURFACE_DEBUG,
                                            MkwVkUiSurface.node, MKWVK_UI_WANT_OPEN, MKWVK_UI_EVENT_OPEN): a surface the
                                            player opens, from the Mods tab or by its key, listed while closed so that
                                            the menu can offer it. All of it new in the Modding API's pull request, as
                                            MKWVK_API_VERSION 42 is: no released host has another;
                                         11: the thumbnails asked of the picture (MkwVkUiSnapshot.captures,
                                            MkwVkUiCapture) and their answer (MKWVK_UI_EVENT_CAPTURED,
                                            MKWVK_UI_VALUE_PIXELS), longshot/capture) */

/* The closed list of elements (spec 11.4): layout, content, input, surfaces. Their names in ui.c's table, in this order */
enum {
    MKWVK_UI_NONE = 0,
    MKWVK_UI_ROW, MKWVK_UI_COLUMN, MKWVK_UI_STACK, MKWVK_UI_GRID, MKWVK_UI_SCROLL, MKWVK_UI_SPACER, MKWVK_UI_DIVIDER,
    MKWVK_UI_TABS, MKWVK_UI_TAB, MKWVK_UI_SECTION,
    MKWVK_UI_TEXT, MKWVK_UI_IMAGE, MKWVK_UI_ICON, MKWVK_UI_BADGE, MKWVK_UI_PROGRESS, MKWVK_UI_BUTTON_PROMPT, MKWVK_UI_CANVAS,
    MKWVK_UI_BUTTON, MKWVK_UI_TOGGLE, MKWVK_UI_CHOICE, MKWVK_UI_SLIDER, MKWVK_UI_TEXT_INPUT, MKWVK_UI_KEYBIND, MKWVK_UI_LIST,
    MKWVK_UI_HUD, MKWVK_UI_WINDOW, MKWVK_UI_SETTINGS_PAGE, MKWVK_UI_WORLD, MKWVK_UI_DEBUG_PAGE,
    MKWVK_UI_COMPARE,   /* (12) two children over each other, a before and after split: value the divider (0..1) */
    MKWVK_UI_MOD_PAGE,  /* (12) another mod's settings page in its place: its children are that mod's nodes */
    MKWVK_UI_TYPE_COUNT
};

/* align (a container's children across its axis), justify (along it) */
enum { MKWVK_UI_ALIGN_DEFAULT, MKWVK_UI_ALIGN_START, MKWVK_UI_ALIGN_CENTER, MKWVK_UI_ALIGN_END, MKWVK_UI_ALIGN_STRETCH };
enum { MKWVK_UI_JUSTIFY_START, MKWVK_UI_JUSTIFY_CENTER, MKWVK_UI_JUSTIFY_END, MKWVK_UI_JUSTIFY_BETWEEN, MKWVK_UI_JUSTIFY_AROUND };
/* color: a token, or MKWVK_UI_COLOR_RGB with MkwVkUiNode.rgb */
enum { MKWVK_UI_COLOR_DEFAULT, MKWVK_UI_COLOR_ACCENT, MKWVK_UI_COLOR_MUTED, MKWVK_UI_COLOR_DANGER, MKWVK_UI_COLOR_INK,
       MKWVK_UI_COLOR_RGB };
/* ButtonPrompt's action */
enum { MKWVK_UI_PROMPT_CONFIRM, MKWVK_UI_PROMPT_BACK, MKWVK_UI_PROMPT_UPDOWN, MKWVK_UI_PROMPT_LEFTRIGHT, MKWVK_UI_PROMPT_TABS,
       MKWVK_UI_PROMPT_KEY };
/* Image's fit: how its picture fills its box */
enum { MKWVK_UI_FIT_CONTAIN, MKWVK_UI_FIT_COVER, MKWVK_UI_FIT_FILL, MKWVK_UI_FIT_NONE };
/* The built-in icons (Icon's name), drawn by the renderer as vector paths (gpu/vk/modui_icons.cpp; no game art). Their
   names, in this order, are MKWVK_UI_ICON_NAMES: the host's list (host/modapi/ui.c) */
#define MKWVK_UI_ICON_NAMES                                                                                                 \
    "heart", "heart-empty", "rupee", "arrow-up", "arrow-down", "arrow-left", "arrow-right", "check", "cross", "plus",      \
    "minus", "gear", "star", "map-pin", "info", "warning", "clock", "eye", "lock", "bell", "home", "search", "person",    \
    "flag", "sword", "shield", "key", "dot", "circle", "square"
enum {
    MKWVK_UI_ICON_HEART, MKWVK_UI_ICON_HEART_EMPTY, MKWVK_UI_ICON_RUPEE, MKWVK_UI_ICON_ARROW_UP, MKWVK_UI_ICON_ARROW_DOWN,
    MKWVK_UI_ICON_ARROW_LEFT, MKWVK_UI_ICON_ARROW_RIGHT, MKWVK_UI_ICON_CHECK, MKWVK_UI_ICON_CROSS, MKWVK_UI_ICON_PLUS,
    MKWVK_UI_ICON_MINUS, MKWVK_UI_ICON_GEAR, MKWVK_UI_ICON_STAR, MKWVK_UI_ICON_MAP_PIN, MKWVK_UI_ICON_INFO,
    MKWVK_UI_ICON_WARNING, MKWVK_UI_ICON_CLOCK, MKWVK_UI_ICON_EYE, MKWVK_UI_ICON_LOCK, MKWVK_UI_ICON_BELL,
    MKWVK_UI_ICON_HOME, MKWVK_UI_ICON_SEARCH, MKWVK_UI_ICON_PERSON, MKWVK_UI_ICON_FLAG, MKWVK_UI_ICON_SWORD,
    MKWVK_UI_ICON_SHIELD, MKWVK_UI_ICON_KEY, MKWVK_UI_ICON_DOT, MKWVK_UI_ICON_CIRCLE, MKWVK_UI_ICON_SQUARE,
    MKWVK_UI_ICON_COUNT
};
/* A HUD root's region of the screen: its roots stack there in load order, never over each other */
enum { MKWVK_UI_REGION_TOP_LEFT, MKWVK_UI_REGION_TOP, MKWVK_UI_REGION_TOP_RIGHT, MKWVK_UI_REGION_LEFT, MKWVK_UI_REGION_CENTER,
       MKWVK_UI_REGION_RIGHT, MKWVK_UI_REGION_BOTTOM_LEFT, MKWVK_UI_REGION_BOTTOM, MKWVK_UI_REGION_BOTTOM_RIGHT,
       MKWVK_UI_REGION_COUNT };
/* (10) DEBUG: a mod's debug page, one a mod. Listed whether open or not (the Mods tab's Debug line and its key open it):
   closed, its root is -1 (nothing of its tree is in the snapshot) and node names it for MKWVK_UI_EVENT_OPEN; open, it is
   drawn as a fullscreen window with the focus (its root, title, key MKWVK_UI_DEBUG_KEY, fullscreen and focus set by the
   host), and the player's close (Esc, B, a right click, its close box) posts MKWVK_UI_EVENT_CLOSE as a window's does */
enum { MKWVK_UI_SURFACE_HUD = 1, MKWVK_UI_SURFACE_WINDOW, MKWVK_UI_SURFACE_SETTINGS, MKWVK_UI_SURFACE_WORLD,
       MKWVK_UI_SURFACE_DEBUG };
#define MKWVK_UI_DEBUG_KEY "$debug"   /* (an open debug page's MkwVkUiSurface.key: no window id of a mod's can be it) */

/* The events a node wants (its on* props): MkwVkUiNode.events */
enum { MKWVK_UI_WANT_PRESS = 1, MKWVK_UI_WANT_CHANGE = 2, MKWVK_UI_WANT_SUBMIT = 4, MKWVK_UI_WANT_FOCUS = 8,
       MKWVK_UI_WANT_BLUR = 16, MKWVK_UI_WANT_CLOSE = 32, MKWVK_UI_WANT_LAYOUT = 64, MKWVK_UI_WANT_MOVE = 128,
       MKWVK_UI_WANT_RESIZE = 256, MKWVK_UI_WANT_POINTER = 512,
       MKWVK_UI_WANT_OPEN = 1024, MKWVK_UI_WANT_RESET = 2048 };
/* MkwVkUiNode.flags */
enum { MKWVK_UI_FLAG_DISABLED = 1, MKWVK_UI_FLAG_AUTOFOCUS = 2, MKWVK_UI_FLAG_OUTLINE = 4, MKWVK_UI_FLAG_WRAP = 8,
       MKWVK_UI_FLAG_BOLD = 16, MKWVK_UI_FLAG_HAS_WIDTH = 32, MKWVK_UI_FLAG_HAS_HEIGHT = 64, MKWVK_UI_FLAG_HAS_SELECTED = 128,
       MKWVK_UI_FLAG_HAS_WRAP = 256, MKWVK_UI_FLAG_HAS_GAP = 512, MKWVK_UI_FLAG_HAS_PADDING = 1024,
       MKWVK_UI_FLAG_SLOT = 2048, /* a declared slot: the roots of the mods that fill it are its last children */
       MKWVK_UI_FLAG_MULTILINE = 8192,          /* (12) a TextInput of several lines */
       MKWVK_UI_FLAG_COMMIT_ON_RELEASE = 16384, /* (12) a Slider set once its drag ends */
       MKWVK_UI_FLAG_PAD = 32768,               /* (12) a Keybind that takes a gamepad's button (its Switch name) */
       MKWVK_UI_FLAG_PASS_INPUT = 65536,        /* (12) a Window that leaves the game its input and its picture undimmed */
       MKWVK_UI_FLAG_FOLLOW_END = 4096 /* a Scroll's or a List's follow="end": kept at its end while it is at its end (the
                                          renderer's modui::follow_offset); a renderer without it ignores it */ };

/* An image of a mod's own (an Image's src, a Canvas's image command): a PNG of its folder, decoded by the host on a thread
   of its own and capped (assets/modding/docs/ui-channel.md, Images). Its pixels belong to the snapshot that lists it, as long as
   the renderer holds that snapshot: the renderer copies them into a texture once (by id) and never keeps the pointer */
enum { MKWVK_UI_IMAGE_LOADING, MKWVK_UI_IMAGE_READY, MKWVK_UI_IMAGE_FAILED };
typedef struct MkwVkUiImage {
    uint32_t id;              /* the image's, never reused in a run: the same file of the same mod is one image */
    uint8_t state;            /* MKWVK_UI_IMAGE_* */
    uint32_t w, h;            /* pixels, READY */
    const uint8_t *rgba;      /* READY: w x h x 4 bytes, RGBA8, rows top first; NULL otherwise */
} MkwVkUiImage;

/* A Canvas's draw list (spec 11.2): commands in the canvas's own virtual px, from its box's top-left, drawn in order and
   cut to its box. Made by the host from the mod's ["draw", id, commands] op, checked and capped, and never changed after:
   a snapshot points at it (it lives as long as one does) */
enum { MKWVK_UI_DRAW_RECT = 1, MKWVK_UI_DRAW_LINE, MKWVK_UI_DRAW_CIRCLE, MKWVK_UI_DRAW_PATH, MKWVK_UI_DRAW_TEXT,
       MKWVK_UI_DRAW_IMAGE, MKWVK_UI_DRAW_CLIP, MKWVK_UI_DRAW_UNCLIP };
/* A draw command's colour kind: MKWVK_UI_DRAW_NONE (none), a token (MKWVK_UI_COLOR_ACCENT..INK; DEFAULT: the ink the
   canvas is drawn with), or MKWVK_UI_COLOR_RGB with its 0xRRGGBBAA */
#define MKWVK_UI_DRAW_NONE 0xFF
typedef struct MkwVkUiDrawCmd {
    uint8_t op;               /* MKWVK_UI_DRAW_* */
    uint8_t fill, stroke;     /* colour kinds; a line's and a text's colour is fill; an image's tint is fill */
    uint8_t align;            /* TEXT: 0 start, 1 centre, 2 end (of x); IMAGE: MKWVK_UI_FIT_* */
    uint8_t bold, closed;     /* TEXT; PATH */
    uint16_t pad_;
    float x, y, w, h;         /* RECT, IMAGE, CLIP: the box; LINE: from (x, y) to (w, h); CIRCLE: the centre, w the radius;
                                 TEXT: where (y its top) */
    float line;               /* RECT, LINE, CIRCLE, PATH: the stroke's width; TEXT: its size */
    float radius;             /* RECT: its corners' */
    uint32_t fill_rgba, stroke_rgba;   /* with MKWVK_UI_COLOR_RGB */
    uint32_t first, count;    /* PATH: points[2 * first ...], count points; TEXT: text[first ...], count bytes */
    uint32_t image;           /* IMAGE: the image's id (MkwVkUiImage.id; one of the snapshot's images) */
} MkwVkUiDrawCmd;
typedef struct MkwVkUiDrawList {
    uint32_t ncmds, npoints, ntext;   /* (npoints: x, y pairs) */
    const MkwVkUiDrawCmd *cmds;
    const float *points;
    const char *text;         /* the texts, one after another, not NUL-terminated */
} MkwVkUiDrawList;

typedef struct MkwVkUiNode {
    uint32_t id;              /* the mod's node id (events name it) */
    uint16_t type;            /* MKWVK_UI_* */
    uint16_t mod;             /* its mod: an index into MkwVkUiSnapshot.mods (a slot's fillers are other mods') */
    int32_t parent, first, next;   /* indexes into nodes; -1 none. Children in order: first, then each one's next */
    uint32_t events;          /* MKWVK_UI_WANT_* */
    uint32_t flags;           /* MKWVK_UI_FLAG_* */
    float width, height;      /* virtual px, when MKWVK_UI_FLAG_HAS_WIDTH / _HEIGHT */
    float grow;               /* a share of the free room along its parent's axis (0 none) */
    float gap;                /* between children (MKWVK_UI_FLAG_HAS_GAP; else the element's default) */
    float padding[4];         /* top, right, bottom, left (MKWVK_UI_FLAG_HAS_PADDING; else the element's default) */
    float size;               /* Text, Icon: the text's size in virtual px (0: the default); Spacer: its length along the axis */
    uint8_t align, justify;   /* MKWVK_UI_ALIGN_*, MKWVK_UI_JUSTIFY_* */
    uint8_t color;            /* MKWVK_UI_COLOR_* */
    uint8_t prompt;           /* ButtonPrompt: MKWVK_UI_PROMPT_* */
    uint32_t rgb;             /* 0xRRGGBB, with MKWVK_UI_COLOR_RGB */
    int32_t columns;          /* Grid: 1 or more */
    int32_t selected;         /* Tabs, List: the selected child (MKWVK_UI_FLAG_HAS_SELECTED; else the renderer's own); Scroll: the child it keeps in view */
    int32_t max_length;       /* TextInput: bytes, 0 the default (4096) */
    double value, min, max, step;   /* Slider; Progress (value of max); Choice (an option's index); Toggle (0 or 1) */
    const char *text;         /* Text's text, TextInput's and Keybind's value ("" none); text_len its bytes */
    uint32_t text_len;
    const char *label, *title, *placeholder, *help, *unit, *focus_key, *key, *src;   /* NULL when not given */
    const char *const *options;   /* Choice: noptions strings; (12) Slider: its own value texts, one a step from min */
    int32_t noptions;
    uint8_t fit;              /* Image: MKWVK_UI_FIT_* (its tint: color and rgb) */
    uint8_t icon;             /* Icon: MKWVK_UI_ICON_* */
    uint8_t text_align;       /* (9) Text: its lines across its box, MKWVK_UI_ALIGN_START..END (DEFAULT: the start);
                                 (12) Window: its dock, 0 none, 1 top, 2 bottom, 3 left, 4 right */
    uint8_t pad_;
    int32_t image;            /* Image: an index into MkwVkUiSnapshot.images; -1 none */
    const MkwVkUiDrawList *draw;   /* Canvas: its draw list, NULL none (nothing drawn) */
} MkwVkUiNode;

typedef struct MkwVkUiSurface {
    uint8_t kind;             /* MKWVK_UI_SURFACE_* */
    uint8_t region, anchor;   /* HUD: MKWVK_UI_REGION_*, and the root's place across its region (MKWVK_UI_ALIGN_START..END) */
    uint8_t focus;            /* window: take the focus when it opens */
    uint16_t mod;             /* index into mods */
    int32_t root;             /* index into nodes */
    float margin;             /* HUD: from the screen's edges, virtual px */
    const char *key;          /* window: its id (unique among its mod's windows) */
    const char *title;        /* window: its title ("" none); the game adds the mod's name */
    uint64_t opened;          /* a number that changes each time the surface is mounted or opened again */
    /* World: where its point is on the picture this frame, as the host projected it at the acquire phase from the view the
       game recorded (host/modapi/camera.c modrt_camera_project): fx 0 the picture's left edge to 1 its right, fy 0 its top
       to 1 its bottom. The root is drawn centred above the point (its bottom edge's middle on it). Not shown while visible
       is 0 (behind the camera, off the picture, beyond its maxDistance, its actor gone, no gameplay view); alpha its fade
       (0 to 1); depth metres from the camera along its view (nearer ones are drawn over farther ones) */
    float fx, fy, depth, alpha;
    uint8_t visible;
    /* World: its occlude prop (MKWVK_UI_OCCLUDE_*): the renderer tests its point against the scene's depth (gpu/vk/
       vk_world_depth.h) and hides it (HIDE, the default), dims it (FADE) or leaves it (NONE) where the scene is in front;
       (7) DEPTH: it is drawn in the scene instead, at point, each pixel tested against the scene's depth (gpu/vk/
       vk_world_layer.h world_labels_publish) */
    uint8_t occlude;
    /* World: billboard, its prop (it faces the camera: as every World root is drawn yet, so it changes nothing drawn); and,
       when it gives metres (its height in the world), that height as virtual px at its point this frame (the host's, through
       the same view: smaller the farther it is). The renderer scales the root to it about its point; 0: its own size */
    uint8_t billboard;
    float metres_px;
    /* (7) World: its point this frame (its at plus its offset, metres, the game's world: what fx and fy were projected from;
       0 while not visible), and its metres prop (0: none). Where a DEPTH root stands in the scene, and how high */
    float point[3];
    float metres;
    /* (6) Window: its x and y props as given (MKWVK_UI_PLACED_X, _Y: each one given), its frame's top-left in the virtual
       space; the renderer keeps it on the screen, and a window the player dragged stays where it was dropped until the mod
       gives another place. resizable: the player may resize it by its corner (its width and height are then the renderer's
       until the mod gives others) */
    uint8_t placed, resizable;
    float x, y;
    /* (6) Window: its fullscreen prop: it fills the virtual space, its title bar at the top and its body under it; its
       place, size and resizable are not used, and the player can neither drag nor resize it */
    uint8_t fullscreen;
    /* (10) its root's node id (MkwVkUiNode.id), for an event of the surface itself; a closed debug page's too, whose root
       is -1: the renderer opens it by MKWVK_UI_EVENT_OPEN on this node */
    uint32_t node;
} MkwVkUiSurface;
enum { MKWVK_UI_PLACED_X = 1, MKWVK_UI_PLACED_Y = 2 };
enum { MKWVK_UI_OCCLUDE_HIDE, MKWVK_UI_OCCLUDE_FADE, MKWVK_UI_OCCLUDE_NONE, MKWVK_UI_OCCLUDE_DEPTH };

typedef struct MkwVkUiMod {
    uint32_t serial;          /* the mod's UI, for events (never reused in a run) */
    const char *id;           /* the manifest's id: the Mods tab's settings page */
    const char *name;         /* its manifest's name, its id when it names none; "Name (id)" when another mod with a UI in
                                 this snapshot has the same name: windows' title bars */
} MkwVkUiMod;

/* (11) A thumbnail the game side asks of the picture (longshot/capture: game/crates/api services/capture.rs): the part of
   the picture the player sees, the scene under the game's overlays (the Insert menu's and every mod's UI left out), scaled
   to w x h. Listed in each snapshot until it is answered: the renderer copies it once (by id, at a later present: vk_replay.cpp
   thumb_ask) and posts MKWVK_UI_EVENT_CAPTURED with its pixels (value MKWVK_UI_VALUE_PIXELS: a its width, b its height, text
   its RGBA8 rows top first, text_len w * h * 4 bytes), or with MKWVK_UI_VALUE_NONE when it could not; node is its id. A
   renderer without it answers none: the game side gives up after a few seconds */
typedef struct MkwVkUiCapture {
    uint32_t id;              /* the ask's, never reused in a run */
    uint32_t w, h;            /* pixels, 16 to 256 each */
    float x, y, cw, ch;       /* the part: fractions of the picture's width and height, from its top left */
} MkwVkUiCapture;

typedef struct MkwVkUiSnapshot {
    uint32_t version;         /* MKWVK_UI_SNAPSHOT_VERSION */
    uint32_t nnodes, nsurfaces, nmods;
    uint64_t serial;          /* one more for each snapshot published */
    uint64_t layout;          /* one more for each snapshot whose trees, props or mounts changed: a snapshot published only
                                 because World points moved keeps the last one's, and its nodes are the same at the same
                                 indexes (what the renderer measured of them still holds) */
    const MkwVkUiNode *nodes;
    const MkwVkUiSurface *surfaces;   /* World roots (load order), HUD roots (load order), then windows, then settings pages,
                                         then debug pages */
    const MkwVkUiMod *mods;           /* in load order */
    uint32_t nimages;
    const MkwVkUiImage *images;       /* the images its nodes and draw lists name, each once */
    uint32_t ncaptures;               /* (11) the thumbnails asked for and not answered yet */
    const MkwVkUiCapture *captures;
} MkwVkUiSnapshot;

/* An event of the renderer's, for the mod that owns the node: copied by ui_post before it returns. OCCLUDED is the host's
   own (a World root's point went behind the scene's depth, value bool true, or came out, false; its node the root's): it
   keeps the count for the "mods: world:" line and never reaches the mod. (6) MOVE: a window dropped where the player dragged
   it (its root's node; value point: a, b its frame's top-left, virtual px); RESIZE: resized by the player (value size: its
   width and its body's height); POINTER: the pointer over a Canvas (value pointer: a, b in the canvas's own virtual px, and
   the text "move", "down", "up" or "leave"), only while its window has the input, its moves at most 30 a second. (10) OPEN:
   the player opened a debug page (the Mods tab's Debug line, or its key; its root's node, MkwVkUiSurface.node): the host
   opens it and the mod hears it (onOpen); CLOSE on an open one, as on a window, closes it (onClose) */
enum { MKWVK_UI_EVENT_PRESS = 1, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_EVENT_SUBMIT, MKWVK_UI_EVENT_FOCUS, MKWVK_UI_EVENT_BLUR,
       MKWVK_UI_EVENT_CLOSE, MKWVK_UI_EVENT_LAYOUT, MKWVK_UI_EVENT_OCCLUDED, MKWVK_UI_EVENT_MOVE, MKWVK_UI_EVENT_RESIZE,
       MKWVK_UI_EVENT_POINTER, MKWVK_UI_EVENT_OPEN, MKWVK_UI_EVENT_CAPTURED,
       MKWVK_UI_EVENT_RESET,   /* (12) Delete on an input: its default asked for (MKWVK_UI_WANT_RESET) */
       MKWVK_UI_EVENT_COUNT };
enum { MKWVK_UI_VALUE_NONE, MKWVK_UI_VALUE_NUMBER, MKWVK_UI_VALUE_BOOL, MKWVK_UI_VALUE_TEXT, MKWVK_UI_VALUE_SIZE,
       MKWVK_UI_VALUE_POINT, MKWVK_UI_VALUE_POINTER, MKWVK_UI_VALUE_PIXELS };
typedef struct MkwVkUiEvent {
    uint32_t mod;             /* MkwVkUiMod.serial */
    uint32_t node;            /* MkwVkUiNode.id */
    uint8_t kind;             /* MKWVK_UI_EVENT_* */
    uint8_t value_kind;       /* MKWVK_UI_VALUE_*: number (a, an index too), bool (a != 0), text, size (a wide, b high), point
                                 (a, b), pointer (a, b and the text) */
    double a, b;
    const char *text;         /* MKWVK_UI_VALUE_TEXT, _POINTER: UTF-8, text_len bytes; (11) _PIXELS: RGBA8 */
    uint32_t text_len;
} MkwVkUiEvent;

#ifdef __cplusplus
}
#endif
