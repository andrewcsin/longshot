/* (longshot) UI2's renderer contract: the draw list the game side's UI thread makes each present
   (game/crates/ui/src/draw.rs, whose types these twin field for field), the input the renderer hands it and what it asks back
   (game/crates/ui/src/input.rs). The contract, for this renderer and any other: docs/dev/reference/ui2-draw-list.md.
   game/game.h's game_ui2_present gives a frame; the renderer's is gpu/vk/vk_ui2.cpp. Plain C: game.h includes it.

   Coordinates are the target's pixels, from its top-left. Colours are linear light (Rec. 709 primaries), premultiplied by
   alpha, 1.0 the paper white: the renderer encodes them for its target. MKW_UI2_VERSION changes with any struct here. */
#ifndef LONGSHOT_UI2_DRAW_H
#define LONGSHOT_UI2_DRAW_H

#include <stddef.h>
#include <stdint.h>

#define MKW_UI2_VERSION 5u

/* a quad's kind */
#define MKW_UI2_QUAD_SHAPE 0u    /* a rounded rect: its fill, and its border inside its edge (a width a side) */
#define MKW_UI2_QUAD_SHADOW 1u   /* a rounded rect's shadow: its fill blurred by a Gaussian of sigma blur (an erf) */
#define MKW_UI2_QUAD_MASK 2u     /* a glyph: the texture's red (an R8 page's coverage) times color */
#define MKW_UI2_QUAD_IMAGE 3u    /* a picture: the texture's RGBA (premultiplied) times color, cut to the radii */
/* a batch's kind */
#define MKW_UI2_BATCH_QUADS 0u   /* count quads from first, instanced */
#define MKW_UI2_BATCH_MESH 1u    /* count indices from first: triangles of MkwUi2Vertex */
/* a batch's texture: 0 none, a page's id with this bit, else an image's id */
#define MKW_UI2_PAGE_BIT 0x80000000u
/* a page's format */
#define MKW_UI2_FORMAT_R8 1u     /* coverage, a byte a texel */
#define MKW_UI2_FORMAT_RGBA8 2u  /* premultiplied RGBA, sRGB-encoded bytes, sampled as linear */

/* the input's actions, pressed (or repeated, as the Insert menu repeats them) this present */
#define MKW_UI2_NAV_UP 1u
#define MKW_UI2_NAV_DOWN 2u
#define MKW_UI2_NAV_LEFT 4u
#define MKW_UI2_NAV_RIGHT 8u
#define MKW_UI2_NAV_CONFIRM 16u
#define MKW_UI2_NAV_BACK 32u
#define MKW_UI2_NAV_TAB_PREV 64u
#define MKW_UI2_NAV_TAB_NEXT 128u
#define MKW_UI2_NAV_RESET 256u
/* the input's switches */
#define MKW_UI2_IN_MENU_OPEN 1u   /* the Insert menu is open: it has every input */
#define MKW_UI2_IN_POINTER_IN 2u  /* the pointer is over the window's client area */
#define MKW_UI2_IN_PAD 4u         /* the last input was the controller's */
#define MKW_UI2_IN_SHIFT 8u
#define MKW_UI2_IN_CTRL 16u
#define MKW_UI2_IN_HOSTED 64u     /* the input is the hosted page's (host_*): the Insert menu's, given to it */
#define MKW_UI2_IN_TAKEN 128u     /* taken holds the serial of the last frame whose texture changes the renderer took */
/* a root group's kind */
#define MKW_UI2_ROOT_SCREEN 0u    /* over the picture: a HUD root, a window */
#define MKW_UI2_ROOT_WORLD 1u     /* a World root: placed at its point on the picture, scaled about it, faded; or in the scene */
#define MKW_UI2_ROOT_HOSTED 2u    /* the page the renderer hosts: drawn by the host where it asked (host_rect) */
#define MKW_UI2_ROOT_HOSTED_BAR 3u /* the hosted page's top Tabs' titles, drawn by the host in its banner (bar_rect) */
/* a World root's occlusion */
#define MKW_UI2_OCCLUDE_NONE 0u
#define MKW_UI2_OCCLUDE_HIDE 1u
#define MKW_UI2_OCCLUDE_FADE 2u
#define MKW_UI2_OCCLUDE_DEPTH 3u
/* what the UI asks back */
#define MKW_UI2_OUT_FOCUS 1u          /* a UI2 window has the focus: its keys, controller and typed text */
#define MKW_UI2_OUT_TEXT 2u           /* a text field is typed into: the window's text input on, ime_rect where */
#define MKW_UI2_OUT_PASS_INPUT 4u     /* the focused window leaves the game its keys and controller (passInput) */
#define MKW_UI2_OUT_POINTER_OVER 8u   /* the pointer is over a UI2 window: a click there is the UI's */
#define MKW_UI2_OUT_ANIMATING 16u     /* something animates: tick again next present */
#define MKW_UI2_OUT_COPY 32u          /* a field's selection copied or cut: copy goes on the system's clipboard (once) */
#define MKW_UI2_OUT_BACK 64u          /* the hosted page did not take Back: the host goes back (the menu closes; once) */
#define MKW_UI2_OUT_CLOSE 128u        /* a hosted page's "@close" control was pressed: the host closes (once) */
/* the mouse's buttons */
#define MKW_UI2_BUTTON_LEFT 1u
#define MKW_UI2_BUTTON_RIGHT 2u
#define MKW_UI2_BUTTON_MIDDLE 4u

/* One quad (112 bytes) */
typedef struct MkwUi2Quad {
    float rect[4];           /* left, top, right, bottom; a shadow's is the shape's (drawn grown by 3 sigma) */
    float uv[4];             /* u0, v0, u1, v1 of the texture over the box (MASK, IMAGE) */
    float color[4];          /* the fill (SHAPE, SHADOW), or what the texture is multiplied by (MASK, IMAGE) */
    float border_color[4];   /* SHAPE */
    float radii[4];          /* top-left, top-right, bottom-right, bottom-left */
    float border[4];         /* the border's widths inside the box: left, top, right, bottom (SHAPE; 0 none) */
    float blur;              /* sigma (SHADOW) */
    uint32_t kind;           /* MKW_UI2_QUAD_* */
    uint32_t clip;           /* an index into the clips, 0 the whole target */
    uint32_t pad;
} MkwUi2Quad;

/* One mesh vertex (24 bytes) */
typedef struct MkwUi2Vertex {
    float pos[2];
    float color[4];   /* linear, premultiplied; a fringe's outer vertices at 0 */
} MkwUi2Vertex;

/* A clip (48 bytes): a pixel shows inside rect (a scissor) and inside the rounded rect round with radii */
typedef struct MkwUi2Clip {
    float rect[4];
    float round[4];
    float radii[4];
} MkwUi2Clip;

/* One batch, drawn in order each over the last */
typedef struct MkwUi2Batch {
    uint32_t kind;      /* MKW_UI2_BATCH_* */
    uint32_t texture;   /* 0, MKW_UI2_PAGE_BIT | a page's id, or an image's id */
    uint32_t first;     /* its first quad, or index */
    uint32_t count;
    uint32_t clip;      /* a mesh's clip (a quad has its own) */
} MkwUi2Batch;

/* An atlas page live, and what of it changed since the last frame taken (48 bytes) */
typedef struct MkwUi2Page {
    uint32_t id;
    uint32_t format;          /* MKW_UI2_FORMAT_* */
    uint32_t width, height;
    uint32_t dirty[4];        /* x, y, width, height (width 0: nothing changed) */
    const uint8_t *pixels;    /* the dirty rect's texels, tightly packed, rows top first; NULL with no dirty rect */
    uint32_t fresh;           /* 1: new since the last frame taken (make its texture) */
    uint32_t pad;
} MkwUi2Page;

/* An image live (24 bytes) */
typedef struct MkwUi2Image {
    uint32_t id;              /* never 0, never with MKW_UI2_PAGE_BIT, never used again in a run */
    uint32_t width, height;
    uint32_t fresh;           /* 1: new since the last frame taken (upload rgba) */
    const uint8_t *rgba;      /* width * height * 4 bytes, premultiplied, sRGB-encoded (fresh only, else NULL) */
} MkwUi2Image;

/* One root's batches (and its slots' fillers'), and how they are placed (88 bytes) */
typedef struct MkwUi2Root {
    uint32_t first, count;    /* its batches */
    uint32_t kind;            /* MKW_UI2_ROOT_* */
    uint32_t occlude;         /* a World root's MKW_UI2_OCCLUDE_* */
    uint64_t key;             /* its mod's serial << 32 | its root's id: the same root from frame to frame */
    float anchor[2];          /* a World root's point as the UI placed it, pixels: its batches are drawn about it */
    float frac[2];            /* its point on the game's picture, 0 to 1: where the renderer moves anchor to */
    float rect[4];            /* its painted box, pixels */
    float point[3];           /* a World root's point in the world, metres */
    float metres;             /* its height in the world (0: its own size on the screen) */
    float scale;              /* its batches scaled by this about anchor (1: as they are) */
    float alpha;              /* its fade, 0 to 1 */
    float depth;              /* metres along the view */
    uint32_t pad;
} MkwUi2Root;

/* One frame (144 bytes): the renderer's from game_ui2_present until its next call */
typedef struct MkwUi2Frame {
    uint32_t version;         /* MKW_UI2_VERSION */
    uint32_t width, height;   /* the target it was laid out for */
    uint32_t same;            /* 1: the lists are the last frame taken's (draw what was uploaded for them again) */
    uint64_t serial;          /* changes with every new list */
    const MkwUi2Quad *quads;
    const MkwUi2Vertex *vertices;
    const uint32_t *indices;
    const MkwUi2Clip *clips;  /* clip 0 the whole target */
    const MkwUi2Batch *batches;
    const MkwUi2Page *pages;
    const uint32_t *dropped_pages;    /* let go since the last frame taken: destroyed once no present in flight samples them */
    const MkwUi2Image *images;
    const uint32_t *dropped_images;
    uint32_t nquads, nvertices, nindices, nclips, nbatches, npages, ndropped_pages, nimages, ndropped_images;
    uint32_t nroots;
    const MkwUi2Root *roots;  /* every batch in one root group, in order */
} MkwUi2Frame;

/* One present's input (136 bytes) */
typedef struct MkwUi2Input {
    uint32_t version;         /* MKW_UI2_VERSION */
    uint32_t flags;           /* MKW_UI2_IN_* */
    float pointer[2];         /* the target's pixels */
    uint32_t buttons;         /* MKW_UI2_BUTTON_* held */
    uint32_t pressed;         /* pressed since the last present */
    uint32_t released;        /* let go since the last present */
    uint32_t nav;             /* MKW_UI2_NAV_* */
    float wheel[2];           /* lines, y up positive */
    float dt;                 /* seconds since the last present */
    uint32_t glyphs;          /* 0 keyboard, 1 Xbox, 2 PlayStation, 3 Switch, 4 Steam Deck */
    const uint16_t *keys;     /* Windows key codes pressed this present */
    const uint8_t *text;      /* typed UTF-8, ntext bytes, not NUL-terminated */
    const uint8_t *compose;   /* the IME's composition, UTF-8 (ncompose 0: none) */
    uint32_t nkeys, ntext, ncompose;
    int32_t compose_caret;    /* bytes into compose, -1 its end */
    float host_rect[4];       /* the page the renderer hosts (host_surface not 0): where, pixels */
    const uint8_t *host_mod;  /* whose: its mod's id, UTF-8, nhost_mod bytes */
    uint32_t nhost_mod;
    uint32_t host_surface;    /* 0 none, 1 the mod's settings page, 2 its debug page */
    float bar_rect[4];        /* the host's banner (left, top, right, bottom, pixels; all 0: none): the hosted page's
                                 top Tabs' titles go there (MKW_UI2_ROOT_HOSTED_BAR), its panels stay in host_rect */
    uint64_t taken;           /* MKW_UI2_IN_TAKEN: the serial of the last frame whose texture changes were taken; until
                                 then a frame's changes are handed over again (carried into newer frames), never dropped */
} MkwUi2Input;

/* What the UI asks of the renderer, as of the last tick done (56 bytes). Its texts are UTF-8, not NUL-terminated, and live
   until the next game_ui2_present */
typedef struct MkwUi2Output {
    uint32_t flags;           /* MKW_UI2_OUT_* */
    uint32_t ncopy;
    float ime_rect[4];        /* the caret's box while typing: left, top, right, bottom */
    const uint8_t *copy;      /* MKW_UI2_OUT_COPY: the text for the clipboard (else NULL) */
    const uint8_t *label;     /* the focused control's name (its label; NULL none): a host's help box's title */
    const uint8_t *help;      /* the focused control's help (NULL none) */
    uint32_t nlabel, nhelp;
} MkwUi2Output;

/* the Rust twins' layout (game/crates/ui/src/draw.rs and input.rs test the same numbers) */
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu
#ifdef __cplusplus
#define MKW_UI2_ASSERT static_assert
#else
#define MKW_UI2_ASSERT _Static_assert
#endif
MKW_UI2_ASSERT(sizeof(MkwUi2Quad) == 112 && offsetof(MkwUi2Quad, radii) == 64 && offsetof(MkwUi2Quad, border) == 80 &&
               offsetof(MkwUi2Quad, kind) == 100 && offsetof(MkwUi2Quad, clip) == 104, "MkwUi2Quad: draw.rs's Quad");
MKW_UI2_ASSERT(sizeof(MkwUi2Vertex) == 24 && sizeof(MkwUi2Clip) == 48 && sizeof(MkwUi2Batch) == 20,
               "MkwUi2Vertex, MkwUi2Clip, MkwUi2Batch: draw.rs's");
MKW_UI2_ASSERT(sizeof(MkwUi2Page) == 48 && offsetof(MkwUi2Page, pixels) == 32 && offsetof(MkwUi2Page, fresh) == 40,
               "MkwUi2Page: draw.rs's Page");
MKW_UI2_ASSERT(sizeof(MkwUi2Image) == 24 && offsetof(MkwUi2Image, rgba) == 16, "MkwUi2Image: draw.rs's Image");
MKW_UI2_ASSERT(sizeof(MkwUi2Frame) == 144 && offsetof(MkwUi2Frame, quads) == 24 && offsetof(MkwUi2Frame, dropped_images) == 88 &&
               offsetof(MkwUi2Frame, nquads) == 96 && offsetof(MkwUi2Frame, roots) == 136, "MkwUi2Frame: draw.rs's FrameC");
MKW_UI2_ASSERT(sizeof(MkwUi2Root) == 88 && offsetof(MkwUi2Root, key) == 16 && offsetof(MkwUi2Root, pad) == 84,
               "MkwUi2Root: draw.rs's RootGroup");
MKW_UI2_ASSERT(sizeof(MkwUi2Input) == 144 && offsetof(MkwUi2Input, keys) == 48 && offsetof(MkwUi2Input, nkeys) == 72 &&
               offsetof(MkwUi2Input, compose_caret) == 84 && offsetof(MkwUi2Input, host_mod) == 104 &&
               offsetof(MkwUi2Input, bar_rect) == 120 && offsetof(MkwUi2Input, taken) == 136,
               "MkwUi2Input: input.rs's InputC");
MKW_UI2_ASSERT(sizeof(MkwUi2Output) == 56 && offsetof(MkwUi2Output, ime_rect) == 8 && offsetof(MkwUi2Output, copy) == 24 &&
               offsetof(MkwUi2Output, nlabel) == 48, "MkwUi2Output: input.rs's OutputC");
#undef MKW_UI2_ASSERT
#endif

#endif
