/* longshot/gfx's gfx.world (Modding API spec 10.1): the world layer, the host's half. A mod's shapes (lines, boxes, circles
   on the ground, billboards) are kept here, checked and capped; at the end of each acquire phase that changed anything the
   host makes one immutable list of every mod's shapes as the renderer's primitives (gpu/vk/mod_world.h: a box as its 12
   edges, a circle as its segments, a shape that follows an actor at the actor's position this frame) and publishes it. The
   renderer takes the newest list (MkwVkHost version 45's world_take), draws it inside the scene after the gameplay upscale,
   tested against the scene's depth, and gives it back (world_give) when it takes a newer one: gpu/vk/vk_world_layer.cpp.
   assets/modding/docs/world.md is the guide, docs/dev/reference/architecture.md#the-world-layer the rules.

     gfx.world.line/box/circle/billboard   check their arguments and the mod's caps (2,000 shapes, 16,384 primitives),
                                           and make a WorldShape
     WorldShape.moveTo/setPoints/setStyle/setText/follow/unfollow/setVisible/release   change it from the next frame

   Threads: everything but world_take and world_give is the game's main thread (the API's calls, the frame's end). The
   published list and the lists the renderer holds are under a short spin lock of their own; a list the renderer gave back is
   freed on the main thread at the next frame's end (its images' references are the main thread's: ui_images.h). With no
   shape ever made, the frame's end is one load and world_take is one relaxed load that answers NULL (gate 5,
   docs/dev/reference/parity-gates.md). */
#include "modrt_internal.h"
#include "ui_images.h"
#include "../../gpu/vk/mod_world.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { K_LINE, K_BOX, K_CIRCLE, K_BILLBOARD };
static const char *const KIND_NAMES[] = {"line", "box", "circle", "billboard"};

#define LINE_COLOR 0xFFCC00FFu
#define BILLBOARD_COLOR 0xFFFFFFFFu
#define LINE_WIDTH 2.0
#define FAR_DEFAULT 60.0
#define SIZE_DEFAULT 0.5
#define PI 3.14159265358979323846

/* A mod's part of the layer: its counts against the caps and its images (a billboard's PNG, ui_images.h) */
typedef struct ModWorld {
    ModRt *m;
    ModUiImages images;
    int nshapes, items;
} ModWorld;

typedef struct Shape {
    uint32_t id;              /* never 0, never used again; the handle's id and generation both */
    ModWorld *w;
    uint8_t kind, occlude, pixels, visible, following;
    double a[3], b[3];        /* line: from, to; box: min, max; circle, billboard: a */
    double radius;
    uint32_t color, background;
    double width, size, far_m, fade_m;   /* (fade_m < 0: a fifth of far_m) */
    char *text;               /* billboard: NUL-terminated, text_len bytes; NULL none */
    size_t text_len;
    ModUiImage *img;          /* billboard: its image (a tree reference), NULL none */
    uint8_t img_state;        /* (the state it had in the last list built: a change makes a new list) */
    uint32_t actor_id, actor_gen;
    int items;                /* what it costs against MKWVK_WORLD_ITEMS_PER_MOD */
} Shape;

static ModWorld **worlds;
static int nworlds, capworlds;
static Shape **shapes;        /* every mod's, in the order they were made */
static int nshapes, capshapes;
static uint32_t next_id;
static int dirty, ever;

/* ---- the published lists ---- */

typedef struct WBlock {
    MkwVkWorldList l;         /* (first: the renderer's pointer is the block's) */
    int refs;                 /* the renderer's holds (under the lock) */
    struct WBlock *next;      /* on the retired list */
    int nheld;
    ModUiImage **held;        /* its images' snapshot references, dropped when it is freed (main thread) */
} WBlock;

static WBlock *latest;        /* (__atomic for world_take's first look; changed under the lock) */
static WBlock *retired;       /* (under the lock) given back, or replaced while not held: freed at the next frame's end */
static uint64_t serial;
static char spin;

static void lock(void) {
    while (__atomic_test_and_set(&spin, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&spin, __ATOMIC_RELAXED)) {
        }
}
static void unlock(void) { __atomic_clear(&spin, __ATOMIC_RELEASE); }

static void block_free(WBlock *b) {
    for (int i = 0; i < b->nheld; i++) modui_image_snap_drop(b->held[i]);
    free(b);
}

static void free_retired(void) {
    if (!__atomic_load_n(&latest, __ATOMIC_RELAXED)) return;   /* (none ever published: nothing can be retired) */
    lock();
    WBlock *r = retired;
    retired = NULL;
    unlock();
    while (r) {
        WBlock *next = r->next;
        block_free(r);
        r = next;
    }
}

/* (MkwVkHost version 45) the renderer's thread: the newest list when its serial is not have, held until world_give */
const MkwVkWorldList *modrt_world_take(uint64_t have) {
    if (!__atomic_load_n(&latest, __ATOMIC_ACQUIRE)) return NULL;   /* (no shape was ever drawn) */
    lock();
    WBlock *b = latest;
    if (b && b->l.serial != have) b->refs++;
    else b = NULL;
    unlock();
    return b ? &b->l : NULL;
}

void modrt_world_give(const MkwVkWorldList *l) {
    if (!l) return;
    WBlock *b = (WBlock *)(uintptr_t)l;
    lock();
    if (--b->refs == 0 && b != latest) b->next = retired, retired = b;
    unlock();
}

static void publish(WBlock *b) {
    lock();
    WBlock *old = latest;
    __atomic_store_n(&latest, b, __ATOMIC_RELEASE);
    if (old && old->refs == 0) old->next = retired, retired = old;
    unlock();
}

/* ---- the checks ---- */

static int finite3(const lsapi_vec3 *v) {
    return isfinite(v->x) && isfinite(v->y) && isfinite(v->z) && fabs(v->x) <= MKWVK_WORLD_FAR_ORIGIN &&
           fabs(v->y) <= MKWVK_WORLD_FAR_ORIGIN && fabs(v->z) <= MKWVK_WORLD_FAR_ORIGIN;
}
static int point_ok(lsapi_ctx *ctx, const char *what, const lsapi_vec3 *v) {
    if (finite3(v)) return 1;
    modrt_message(ctx, "%s is a point {x, y, z} in metres, each a number within %g of the world's origin", what,
                  MKWVK_WORLD_FAR_ORIGIN);
    return 0;
}
static void put3(double out[3], const lsapi_vec3 *v) { out[0] = v->x, out[1] = v->y, out[2] = v->z; }

static int hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}
/* "#rrggbb" or "#rrggbbaa" as 0xRRGGBBAA: 1, or 0 */
int modrt_world_color(const char *s, size_t n, uint32_t *out) {
    if (!s || (n != 7 && n != 9) || s[0] != '#') return 0;
    uint32_t v = 0;
    for (size_t i = 1; i < n; i++) {
        const int d = hex(s[i]);
        if (d < 0) return 0;
        v = v << 4 | (uint32_t)d;
    }
    *out = n == 7 ? v << 8 | 0xFFu : v;
    return 1;
}
static int color_ok(lsapi_ctx *ctx, const char *what, lsapi_str s, uint32_t *out) {
    if (modrt_world_color(s.ptr, s.len, out)) return 1;
    modrt_message(ctx, "%s is a colour \"#rrggbb\" or \"#rrggbbaa\", given \"%.*s\"", what, (int)(s.len < 40 ? s.len : 40),
                  s.ptr ? s.ptr : "");
    return 0;
}

/* The distances of a style or a billboard's options, into far_m and fade_m (fade -1: a fifth of far) */
static int distance_ok(lsapi_ctx *ctx, bool has_far, double far, bool has_fade, double fade, double *far_m, double *fade_m) {
    if (has_far) {
        if (!(far >= 1.0 && far <= MKWVK_WORLD_DISTANCE_MAX)) {
            modrt_message(ctx, "maxDistance is from 1 to %g metres, given %g", MKWVK_WORLD_DISTANCE_MAX, far);
            return 0;
        }
        *far_m = far;
    }
    if (has_fade) {
        if (!(fade >= 0.0 && fade <= *far_m)) {
            modrt_message(ctx, "fade is from 0 to maxDistance (%g metres), given %g", *far_m, fade);
            return 0;
        }
        *fade_m = fade;
    } else if (has_far && *fade_m > *far_m) {
        *fade_m = -1;   /* (a fade the new distance no longer holds: a fifth of it) */
    }
    return 1;
}

/* A style's fields into s (each given one checked; nothing changed unless all are good) */
static int style_ok(lsapi_ctx *ctx, const lsapi_world_style *st, Shape *s) {
    Shape t = *s;
    if (!st) return 1;
    if (st->has_color && !color_ok(ctx, "style.color", st->color, &t.color)) return 0;
    if (st->has_width) {
        if (t.kind == K_BILLBOARD) {
            modrt_message(ctx, "style.width is a line's: a billboard's size is its options' size or pixels");
            return 0;
        }
        if (!(st->width >= MKWVK_WORLD_WIDTH_MIN && st->width <= MKWVK_WORLD_WIDTH_MAX)) {
            modrt_message(ctx, "style.width is from %g to %g pixels, given %g", MKWVK_WORLD_WIDTH_MIN, MKWVK_WORLD_WIDTH_MAX,
                          st->width);
            return 0;
        }
        t.width = st->width;
    }
    if (st->has_occlude) {
        if ((int)st->occlude < 0 || st->occlude >= LSAPI_WORLD_OCCLUDE_COUNT) {
            modrt_message(ctx, "style.occlude is one of hide, fade, none");
            return 0;
        }
        t.occlude = (uint8_t)st->occlude;
    }
    if (!distance_ok(ctx, st->has_max_distance, st->max_distance, st->has_fade, st->fade, &t.far_m, &t.fade_m)) return 0;
    s->color = t.color, s->width = t.width, s->occlude = t.occlude, s->far_m = t.far_m, s->fade_m = t.fade_m;
    return 1;
}

/* ---- a mod's part ---- */

static ModWorld *world_of(ModRt *m, int make) {
    for (int i = 0; i < nworlds; i++)
        if (worlds[i]->m == m) return worlds[i];
    if (!make) return NULL;
    if (nworlds == capworlds) {
        const int cap = capworlds ? capworlds * 2 : 8;
        ModWorld **grown = (ModWorld **)realloc(worlds, sizeof *grown * (size_t)cap);
        if (!grown) return NULL;
        worlds = grown, capworlds = cap;
    }
    ModWorld *w = (ModWorld *)calloc(1, sizeof *w);
    if (!w) return NULL;
    w->m = m;
    w->images.root = m->root, w->images.mod_id = m->id;
    worlds[nworlds++] = w;
    return w;
}

static int cost_of(const Shape *s) {
    switch (s->kind) {
    case K_LINE: return 1;
    case K_BOX: return 12;
    case K_CIRCLE: return MKWVK_WORLD_CIRCLE_SEGMENTS;
    default: return s->text ? (int)s->text_len + (s->background ? 1 : 0) : 1;
    }
}

/* Room for a shape of cost `items` (more: the change of one already counted): 1, or 0 with a LimitError's message */
static int room(lsapi_ctx *ctx, ModWorld *w, int more_shapes, int items) {
    if (more_shapes && w->nshapes >= MKWVK_WORLD_SHAPES_PER_MOD) {
        modrt_message(ctx, "the mod has %d world shapes already: release one first", w->nshapes);
        return 0;
    }
    if (w->items + items > MKWVK_WORLD_ITEMS_PER_MOD) {
        modrt_message(ctx, "the mod's world shapes would come to %d primitives, over the %d a mod may have (a line is 1, a "
                      "box 12, a circle %d, a text 1 a byte)", w->items + items, MKWVK_WORLD_ITEMS_PER_MOD,
                      MKWVK_WORLD_CIRCLE_SEGMENTS);
        return 0;
    }
    return 1;
}

static void shape_free(Shape *s) {
    if (!s) return;
    if (s->img) modui_image_drop(s->img);
    free(s->text);
    free(s);
}

static Shape *live(ModRt *m, lsapi_handle h) {
    for (int i = 0; i < nshapes; i++)
        if (shapes[i]->id == h.id && h.generation == h.id && shapes[i]->w->m == m) return shapes[i];
    return NULL;
}

static lsapi_status stale(lsapi_ctx *ctx) {
    modrt_message(ctx, "the world shape was released");
    return LSAPI_E_STALE_HANDLE;
}

/* A new shape of the mod's, its fields set by the caller after: NULL with the status in *st */
static Shape *shape_new(lsapi_ctx *ctx, int kind, ModWorld **out, lsapi_status *st) {
    *st = LSAPI_E_HOST;
    ModWorld *w = world_of(ctx->mod, 1);
    Shape *s = w ? (Shape *)calloc(1, sizeof *s) : NULL;
    if (!s) {
        modrt_message(ctx, "out of memory");
        return NULL;
    }
    s->w = w, s->kind = (uint8_t)kind, s->visible = 1, s->occlude = MKWVK_WORLD_OCCLUDE_HIDE;
    s->color = kind == K_BILLBOARD ? BILLBOARD_COLOR : LINE_COLOR;
    s->width = LINE_WIDTH, s->size = SIZE_DEFAULT, s->far_m = FAR_DEFAULT, s->fade_m = -1;
    *out = w;
    return s;
}

/* The shape taken into the list, counted, its handle in *out */
static lsapi_status shape_add(lsapi_ctx *ctx, Shape *s, lsapi_handle *out) {
    ModWorld *w = s->w;
    if (nshapes == capshapes) {
        const int cap = capshapes ? capshapes * 2 : 64;
        Shape **grown = (Shape **)realloc(shapes, sizeof *grown * (size_t)cap);
        if (!grown) {
            shape_free(s);
            modrt_message(ctx, "out of memory");
            return LSAPI_E_HOST;
        }
        shapes = grown, capshapes = cap;
    }
    if (!++next_id) ++next_id;
    s->id = next_id;
    s->items = cost_of(s);
    shapes[nshapes++] = s;
    w->nshapes++, w->items += s->items;
    dirty = ever = 1;
    *out = (lsapi_handle){s->id, s->id, LSAPI_HANDLE_WORLD_SHAPE};
    return LSAPI_OK;
}

static lsapi_status two_points(lsapi_ctx *ctx, int kind, const lsapi_vec3 *a, const lsapi_vec3 *b, const lsapi_world_style *style,
                               lsapi_handle *out) {
    const char *an = kind == K_BOX ? "min" : "from", *bn = kind == K_BOX ? "max" : "to";
    if (!point_ok(ctx, an, a) || !point_ok(ctx, bn, b)) return LSAPI_E_ARGUMENT;
    if (kind == K_BOX && (a->x > b->x || a->y > b->y || a->z > b->z)) {
        modrt_message(ctx, "a box's min is not more than its max on any axis (min {%g, %g, %g}, max {%g, %g, %g})", a->x, a->y,
                      a->z, b->x, b->y, b->z);
        return LSAPI_E_ARGUMENT;
    }
    ModWorld *w;
    lsapi_status st;
    Shape *s = shape_new(ctx, kind, &w, &st);
    if (!s) return st;
    put3(s->a, a), put3(s->b, b);
    if (!style_ok(ctx, style, s)) return shape_free(s), LSAPI_E_ARGUMENT;
    if (!room(ctx, w, 1, cost_of(s))) return shape_free(s), LSAPI_E_LIMIT;
    return shape_add(ctx, s, out);
}

lsapi_status lsapi_impl_gfx_world_line(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to, const lsapi_world_style *style,
                                       lsapi_handle *out) {
    return two_points(ctx, K_LINE, from, to, style, out);
}

lsapi_status lsapi_impl_gfx_world_box(lsapi_ctx *ctx, const lsapi_vec3 *min, const lsapi_vec3 *max, const lsapi_world_style *style,
                                      lsapi_handle *out) {
    return two_points(ctx, K_BOX, min, max, style, out);
}

lsapi_status lsapi_impl_gfx_world_circle(lsapi_ctx *ctx, const lsapi_vec3 *center, double radius, const lsapi_world_style *style,
                                         lsapi_handle *out) {
    if (!point_ok(ctx, "center", center)) return LSAPI_E_ARGUMENT;
    if (!(radius > 0 && radius <= MKWVK_WORLD_RADIUS_MAX)) {
        modrt_message(ctx, "radius is more than 0 and at most %g metres, given %g", MKWVK_WORLD_RADIUS_MAX, radius);
        return LSAPI_E_ARGUMENT;
    }
    ModWorld *w;
    lsapi_status st;
    Shape *s = shape_new(ctx, K_CIRCLE, &w, &st);
    if (!s) return st;
    put3(s->a, center);
    s->radius = radius;
    if (!style_ok(ctx, style, s)) return shape_free(s), LSAPI_E_ARGUMENT;
    if (!room(ctx, w, 1, cost_of(s))) return shape_free(s), LSAPI_E_LIMIT;
    return shape_add(ctx, s, out);
}

static int text_ok(lsapi_ctx *ctx, lsapi_str t) {
    if (t.len > MKWVK_WORLD_TEXT) {
        modrt_message(ctx, "a billboard's text is at most %d bytes, given %zu", MKWVK_WORLD_TEXT, t.len);
        return 0;
    }
    if (t.len && (!t.ptr || !modrt_utf8(t.ptr, t.len) || memchr(t.ptr, 0, t.len))) {
        modrt_message(ctx, "a billboard's text is UTF-8 with no NUL");
        return 0;
    }
    return 1;
}
static char *dup_text(lsapi_str t) {
    char *c = (char *)malloc(t.len + 1);
    if (c) memcpy(c, t.ptr ? t.ptr : "", t.len), c[t.len] = 0;
    return c;
}

lsapi_status lsapi_impl_gfx_world_billboard(lsapi_ctx *ctx, const lsapi_vec3 *at, const lsapi_billboard_options *o,
                                            lsapi_handle *out) {
    if (!point_ok(ctx, "at", at)) return LSAPI_E_ARGUMENT;
    ModWorld *w;
    lsapi_status st;
    Shape *s = shape_new(ctx, K_BILLBOARD, &w, &st);
    if (!s) return st;
    put3(s->a, at);
    st = LSAPI_E_ARGUMENT;
    if (o) {
        if (o->has_image && o->has_text) {
            modrt_message(ctx, "a billboard shows an image or a text, not both: make two billboards");
            goto fail;
        }
        if (o->has_size && o->has_pixels) {
            modrt_message(ctx, "a billboard's height is in metres (size) or on the screen (pixels), not both");
            goto fail;
        }
        if (o->has_size) {
            if (!(o->size >= MKWVK_WORLD_SIZE_MIN && o->size <= MKWVK_WORLD_SIZE_MAX)) {
                modrt_message(ctx, "options.size is from %g to %g metres, given %g", MKWVK_WORLD_SIZE_MIN, MKWVK_WORLD_SIZE_MAX,
                              o->size);
                goto fail;
            }
            s->size = o->size;
        }
        if (o->has_pixels) {
            if (!(o->pixels >= MKWVK_WORLD_PIXELS_MIN && o->pixels <= MKWVK_WORLD_PIXELS_MAX)) {
                modrt_message(ctx, "options.pixels is from %g to %g, given %g", MKWVK_WORLD_PIXELS_MIN, MKWVK_WORLD_PIXELS_MAX,
                              o->pixels);
                goto fail;
            }
            s->size = o->pixels, s->pixels = 1;
        }
        if (o->has_color && !color_ok(ctx, "options.color", o->color, &s->color)) goto fail;
        if (o->has_background) {
            if (!o->has_text) {
                modrt_message(ctx, "options.background is a text's: this billboard has no text");
                goto fail;
            }
            if (!color_ok(ctx, "options.background", o->background, &s->background)) goto fail;
        }
        if (o->has_occlude) {
            if ((int)o->occlude < 0 || o->occlude >= LSAPI_WORLD_OCCLUDE_COUNT) {
                modrt_message(ctx, "options.occlude is one of hide, fade, none");
                goto fail;
            }
            s->occlude = (uint8_t)o->occlude;
        }
        if (!distance_ok(ctx, o->has_max_distance, o->max_distance, o->has_fade, o->fade, &s->far_m, &s->fade_m)) goto fail;
        if (o->has_text) {
            if (!text_ok(ctx, o->text)) goto fail;
            if (!(s->text = dup_text(o->text))) {
                modrt_message(ctx, "out of memory");
                st = LSAPI_E_HOST;
                goto fail;
            }
            s->text_len = o->text.len;
        }
    }
    if (!room(ctx, w, 1, cost_of(s))) {
        st = LSAPI_E_LIMIT;
        goto fail;
    }
    if (o && o->has_image) {   /* (last: an image counts against the mod's images at once) */
        char path[MODUI_IMAGE_PATH + 1], why[200];
        if (o->image.len > MODUI_IMAGE_PATH) {
            modrt_message(ctx, "options.image is a path of at most %d bytes", MODUI_IMAGE_PATH);
            goto fail;
        }
        memcpy(path, o->image.ptr ? o->image.ptr : "", o->image.len), path[o->image.len] = 0;
        if (!modui_image_path_ok(path, why, sizeof why) || !(s->img = modui_image_get(&w->images, path, why, sizeof why))) {
            modrt_message(ctx, "options.image: %s", why);
            goto fail;
        }
        s->img_state = MKWVK_UI_IMAGE_LOADING;
    }
    return shape_add(ctx, s, out);
fail:
    shape_free(s);
    return st;
}

lsapi_status lsapi_impl_world_shape_move_to(lsapi_ctx *ctx, lsapi_handle self, const lsapi_vec3 *at) {
    Shape *s = live(ctx->mod, self);
    if (!s) return stale(ctx);
    if (!point_ok(ctx, "at", at)) return LSAPI_E_ARGUMENT;
    double d[3] = {at->x - s->a[0], at->y - s->a[1], at->z - s->a[2]};
    if (s->kind == K_LINE || s->kind == K_BOX) {
        const lsapi_vec3 b = {s->b[0] + d[0], s->b[1] + d[1], s->b[2] + d[2]};
        if (!finite3(&b)) {
            modrt_message(ctx, "moved to {%g, %g, %g}, its other point would be past %g of the world's origin", at->x, at->y, at->z,
                          MKWVK_WORLD_FAR_ORIGIN);
            return LSAPI_E_ARGUMENT;
        }
        put3(s->b, &b);
    }
    put3(s->a, at);
    dirty = 1;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_shape_set_points(lsapi_ctx *ctx, lsapi_handle self, const lsapi_vec3 *a, const lsapi_vec3 *b) {
    Shape *s = live(ctx->mod, self);
    if (!s) return stale(ctx);
    if (s->kind != K_LINE && s->kind != K_BOX) {
        modrt_message(ctx, "a %s has one point: moveTo(at) moves it", KIND_NAMES[s->kind]);
        return LSAPI_E_ARGUMENT;
    }
    const char *an = s->kind == K_BOX ? "min" : "from", *bn = s->kind == K_BOX ? "max" : "to";
    if (!point_ok(ctx, an, a) || !point_ok(ctx, bn, b)) return LSAPI_E_ARGUMENT;
    if (s->kind == K_BOX && (a->x > b->x || a->y > b->y || a->z > b->z)) {
        modrt_message(ctx, "a box's min is not more than its max on any axis");
        return LSAPI_E_ARGUMENT;
    }
    put3(s->a, a), put3(s->b, b);
    dirty = 1;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_shape_set_style(lsapi_ctx *ctx, lsapi_handle self, const lsapi_world_style *style) {
    Shape *s = live(ctx->mod, self);
    if (!s) return stale(ctx);
    if (!style_ok(ctx, style, s)) return LSAPI_E_ARGUMENT;
    dirty = 1;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_shape_set_text(lsapi_ctx *ctx, lsapi_handle self, lsapi_str text) {
    Shape *s = live(ctx->mod, self);
    if (!s) return stale(ctx);
    if (s->kind != K_BILLBOARD || !s->text) {
        modrt_message(ctx, "setText is a text billboard's (made with options.text); this is a %s%s", KIND_NAMES[s->kind],
                      s->kind == K_BILLBOARD ? " without one" : "");
        return LSAPI_E_ARGUMENT;
    }
    if (!text_ok(ctx, text)) return LSAPI_E_ARGUMENT;
    if (text.len == s->text_len && !memcmp(text.ptr ? text.ptr : "", s->text, text.len)) return LSAPI_OK;
    const int cost = (int)text.len + (s->background ? 1 : 0);
    if (!room(ctx, s->w, 0, cost - s->items)) return LSAPI_E_LIMIT;
    char *c = dup_text(text);
    if (!c) {
        modrt_message(ctx, "out of memory");
        return LSAPI_E_HOST;
    }
    free(s->text);
    s->text = c, s->text_len = text.len;
    s->w->items += cost - s->items, s->items = cost;
    dirty = 1;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_shape_follow(lsapi_ctx *ctx, lsapi_handle self, lsapi_handle actor) {
    Shape *s = live(ctx->mod, self);
    if (!s) return stale(ctx);
    s->following = 1, s->actor_id = actor.id, s->actor_gen = actor.generation;
    dirty = 1;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_shape_unfollow(lsapi_ctx *ctx, lsapi_handle self) {
    Shape *s = live(ctx->mod, self);
    if (!s) return stale(ctx);
    if (s->following) s->following = 0, dirty = 1;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_shape_set_visible(lsapi_ctx *ctx, lsapi_handle self, bool visible) {
    Shape *s = live(ctx->mod, self);
    if (!s) return stale(ctx);
    if (s->visible != (uint8_t)visible) s->visible = (uint8_t)visible, dirty = 1;
    return LSAPI_OK;
}

static void drop(int i) {
    Shape *s = shapes[i];
    memmove(&shapes[i], &shapes[i + 1], sizeof *shapes * (size_t)(nshapes - i - 1));
    nshapes--;
    s->w->nshapes--, s->w->items -= s->items;
    shape_free(s);
    dirty = 1;
}

lsapi_status lsapi_impl_world_shape_release(lsapi_ctx *ctx, lsapi_handle self) {
    Shape *s = live(ctx->mod, self);
    if (!s) return LSAPI_OK;
    for (int i = 0; i < nshapes; i++)
        if (shapes[i] == s) {
            drop(i);
            break;
        }
    return LSAPI_OK;
}

void modrt_world_gone(ModRt *m) {
    if (!ever) return;   /* (no shape was ever made) */
    ModWorld *w = world_of(m, 0);
    if (!w) return;
    for (int i = nshapes - 1; i >= 0; i--)
        if (shapes[i]->w == w) drop(i);
    modui_images_gone(&w->images);   /* (a list may still hold its images: they outlive the mod) */
    for (int i = 0; i < nworlds; i++)
        if (worlds[i] == w) {
            memmove(&worlds[i], &worlds[i + 1], sizeof *worlds * (size_t)(nworlds - i - 1));
            nworlds--;
            break;
        }
    free(w);
}

/* ---- the frame's list ---- */

typedef struct Build {
    MkwVkWorldItem *items;
    int n, cap;
    char *text;
    size_t ntext, captext;
    ModUiImage *images[MKWVK_WORLD_IMAGES];
    int nimages;
    int failed;
    int waiting, gone, hidden;   /* (shapes not in the list: their image not ready, their actor gone, hidden by the mod) */
} Build;

static MkwVkWorldItem *item(Build *b) {
    if (b->n >= MKWVK_WORLD_ITEMS) return NULL;
    if (b->n == b->cap) {
        const int cap = b->cap ? b->cap * 2 : 256;
        MkwVkWorldItem *grown = (MkwVkWorldItem *)realloc(b->items, sizeof *grown * (size_t)cap);
        if (!grown) return b->failed = 1, NULL;
        b->items = grown, b->cap = cap;
    }
    MkwVkWorldItem *it = &b->items[b->n++];
    memset(it, 0, sizeof *it);
    return it;
}

static void set3(float out[3], const double v[3], const double base[3]) {
    for (int k = 0; k < 3; k++) out[k] = (float)(v[k] + base[k]);
}

static void line_item(Build *b, const Shape *s, const double p[3], const double q[3], const double base[3]) {
    MkwVkWorldItem *it = item(b);
    if (!it) return;
    it->kind = MKWVK_WORLD_LINE, it->occlude = s->occlude, it->color = s->color, it->size = (float)s->width;
    it->far_m = (float)s->far_m, it->fade_m = (float)(s->fade_m >= 0 ? s->fade_m : s->far_m * 0.2);
    set3(it->a, p, base), set3(it->b, q, base);
}

static void emit(Build *b, Shape *s, const double base[3]) {
    switch (s->kind) {
    case K_LINE:
        line_item(b, s, s->a, s->b, base);
        break;
    case K_BOX: {
        double c[8][3];
        for (int i = 0; i < 8; i++)
            c[i][0] = (i & 1 ? s->b : s->a)[0], c[i][1] = (i & 2 ? s->b : s->a)[1], c[i][2] = (i & 4 ? s->b : s->a)[2];
        for (int i = 0; i < 8; i++)   /* (the 12 edges: each corner to the one past it along each axis) */
            for (int bit = 1; bit < 8; bit <<= 1)
                if (!(i & bit)) line_item(b, s, c[i], c[i | bit], base);
        break;
    }
    case K_CIRCLE: {
        const int n = MKWVK_WORLD_CIRCLE_SEGMENTS;
        for (int i = 0; i < n; i++) {
            const double t0 = 2.0 * PI * i / n, t1 = 2.0 * PI * (i + 1) / n;
            const double p[3] = {s->a[0] + s->radius * cos(t0), s->a[1], s->a[2] + s->radius * sin(t0)};
            const double q[3] = {s->a[0] + s->radius * cos(t1), s->a[1], s->a[2] + s->radius * sin(t1)};
            line_item(b, s, p, q, base);
        }
        break;
    }
    default: {
        uint32_t image = 0;
        if (s->img) {
            MkwVkUiImage v;
            modui_image_view(s->img, &v);
            s->img_state = v.state;
            if (v.state != MKWVK_UI_IMAGE_READY) {
                b->waiting++;
                return;
            }
            int k = 0;
            while (k < b->nimages && b->images[k] != s->img) k++;
            if (k == b->nimages) {
                if (k >= MKWVK_WORLD_IMAGES) return;   /* (past every mod's 64 together: not drawn) */
                b->images[b->nimages++] = s->img;
            }
            image = (uint32_t)k + 1;
        }
        if (s->text && !s->text_len) return;   /* (an empty text: nothing) */
        MkwVkWorldItem *it = item(b);
        if (!it) return;
        it->kind = s->text ? MKWVK_WORLD_TEXT_ITEM : MKWVK_WORLD_QUAD;
        it->occlude = s->occlude, it->pixels = s->pixels, it->color = s->color, it->background = s->background;
        it->size = (float)s->size, it->image = image;
        it->far_m = (float)s->far_m, it->fade_m = (float)(s->fade_m >= 0 ? s->fade_m : s->far_m * 0.2);
        set3(it->a, s->a, base);
        if (s->text) {
            if (b->ntext + s->text_len > b->captext) {
                size_t cap = b->captext ? b->captext * 2 : 1024;
                while (cap < b->ntext + s->text_len) cap *= 2;
                char *grown = (char *)realloc(b->text, cap);
                if (!grown) return b->failed = 1, (void)b->n--;
                b->text = grown, b->captext = cap;
            }
            memcpy(b->text + b->ntext, s->text, s->text_len);
            it->text = (uint32_t)b->ntext, it->text_len = (uint32_t)s->text_len;
            b->ntext += s->text_len;
        }
    }
    }
}

/* Whether this frame needs a new list: a change made, a shape that follows an actor, an image that became ready */
static int needed(void) {
    if (dirty) return 1;
    for (int i = 0; i < nshapes; i++) {
        const Shape *s = shapes[i];
        if (!s->visible) continue;
        if (s->following) return 1;
        if (s->img) {
            MkwVkUiImage v;
            modui_image_view(s->img, &v);
            if (v.state != s->img_state) return 1;
        }
    }
    return 0;
}

#define SAY_NS 1000000000LL

void modrt_world_frame_end(void) {
    free_retired();
    if (!ever || !needed()) return;
    dirty = 0;
    Build b;
    memset(&b, 0, sizeof b);
    static const double zero[3] = {0, 0, 0};
    int shown = 0;
    for (int r = 0; r < modrt_nrunning; r++) {   /* (the mods' load order, then the order they were made in) */
        ModWorld *w = world_of(modrt_running[r], 0);
        if (!w || !w->nshapes || modrt_running[r]->stopped) continue;
        for (int i = 0; i < nshapes; i++) {
            Shape *s = shapes[i];
            if (s->w != w) continue;
            if (!s->visible) {
                b.hidden++;
                continue;
            }
            double base[3];
            const double *at = zero;
            if (s->following) {
                if (!modrt_actor_position(s->actor_id, s->actor_gen, base)) {
                    b.gone++;
                    continue;
                }
                at = base;
            }
            const int before = b.n;
            emit(&b, s, at);
            shown += b.n > before;
        }
    }
    const size_t items = sizeof(MkwVkWorldItem) * (size_t)b.n, images = sizeof(MkwVkUiImage) * (size_t)b.nimages,
                 held = sizeof(ModUiImage *) * (size_t)b.nimages;
    WBlock *blk = b.failed ? NULL : (WBlock *)malloc(sizeof *blk + items + images + held + b.ntext + 1);
    if (!blk) {
        free(b.items), free(b.text);
        hos_log_at(MODRT_LOG_WARN, "mods: gfx world: out of memory for the frame's list: the last one is drawn");
        dirty = 1;   /* (tried again next frame) */
        return;
    }
    char *at = (char *)(blk + 1);
    MkwVkWorldItem *it = (MkwVkWorldItem *)at;
    at += items;
    MkwVkUiImage *im = (MkwVkUiImage *)at;
    at += images;
    blk->held = (ModUiImage **)at;
    at += held;
    char *text = at;
    if (b.n) memcpy(it, b.items, items);
    if (b.ntext) memcpy(text, b.text, b.ntext);
    text[b.ntext] = 0;
    for (int i = 0; i < b.nimages; i++) {
        modui_image_view(b.images[i], &im[i]);
        modui_image_snap_hold(b.images[i]);
        blk->held[i] = b.images[i];
    }
    blk->nheld = b.nimages, blk->refs = 0, blk->next = NULL;
    blk->l.version = MKWVK_WORLD_VERSION;
    blk->l.nitems = (uint32_t)b.n, blk->l.ntext = (uint32_t)b.ntext, blk->l.nimages = (uint32_t)b.nimages;
    blk->l.serial = ++serial;
    blk->l.items = it, blk->l.text = text, blk->l.images = im;
    free(b.items), free(b.text);
    publish(blk);
    /* (said when what is drawn changes, at most once a second: a run whose shapes do not show says where they went) */
    static int said[5] = {-1, -1, -1, -1, -1};
    static int64_t next_say;
    const int now[5] = {nshapes, shown, b.n, b.waiting, b.gone + b.hidden};
    const int64_t t = hos_now_ns();
    if (memcmp(now, said, sizeof now) && t >= next_say) {
        memcpy(said, now, sizeof now);
        next_say = t + SAY_NS;
        hos_log_at(MODRT_LOG_INFO, "mods: gfx world: %d shapes, %d in the list as %d primitives; not drawn: %d waiting for their "
                   "image, %d whose actor is gone, %d hidden%s", nshapes, shown, b.n, b.waiting, b.gone, b.hidden,
                   b.n >= MKWVK_WORLD_ITEMS ? " (the list is full: 65,536 primitives)" : "");
    }
}

/* (tests) The published list, as the renderer would take it: no hold */
const MkwVkWorldList *modrt_world_peek(void) {
    WBlock *b = __atomic_load_n(&latest, __ATOMIC_ACQUIRE);
    return b ? &b->l : NULL;
}
