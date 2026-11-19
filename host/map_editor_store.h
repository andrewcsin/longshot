/* (longshot) The map editor's table of placed objects, as the renderer gets it (MkwVkHost.map_acquire, gpu/vk/vk_api.h): the
   pure part of host/map_editor_data.c, header only so tests/test_map_editor_host.py can compile it with invented data.

   A snapshot is made once, whole, from the reader's tables (host/oot_banc.h, and host/map_editor_light_snap.h for the lighting and
   the models) and never changes after: its objects, lights, models and every string live in blocks of its own (an arena: the
   blocks are never moved, so a pointer into it stays good) that are freed together with it. The store holds the current one, counts
   the renderer's holds of it, and gives back a snapshot to free only when it has been replaced and the last hold is released. No
   locking here: the caller's lock covers every call (host/map_editor_data.c: one SRW lock; the worker builds a snapshot outside it
   and only publishes inside). */
#pragma once
#include "oot_banc.h"
#include "oot_model_class.h"
#include "../gpu/vk/vk_api.h"
#include <stdlib.h>
#include <string.h>

/* ---- the arena: zeroed, 8-byte aligned pieces out of blocks of 64 KB (a bigger piece has a block to itself) ---- */
typedef struct SnapBlock {
    struct SnapBlock *next;
    size_t used, cap;   /* bytes of data[] */
    max_align_t align_;
} SnapBlock;
#define SNAP_BLOCK_BYTES ((size_t)64 << 10)

typedef struct {
    SnapBlock *head;    /* the block being filled */
    size_t bytes;       /* handed out (the weight of what the snapshot holds) */
    size_t reserved;    /* allocated, blocks' headers included */
    int failed;         /* an allocation did not succeed: the snapshot is not usable */
} SnapArena;

static inline void *snap_alloc(SnapArena *a, size_t n) {
    n = (n + 7u) & ~(size_t)7u;
    if (!n) n = 8;
    if (a->failed) return NULL;
    const int big = n > SNAP_BLOCK_BYTES;
    if (big || !a->head || a->head->cap - a->head->used < n) {
        SnapBlock *b = (SnapBlock *)calloc(1, sizeof *b + (big ? n : SNAP_BLOCK_BYTES));
        if (!b) return a->failed = 1, NULL;
        b->cap = big ? n : SNAP_BLOCK_BYTES;
        a->reserved += sizeof *b + b->cap;
        if (big) {   /* (a block of its own goes below the head: the head keeps its room) */
            b->used = n, a->bytes += n;
            if (a->head) b->next = a->head->next, a->head->next = b;
            else a->head = b;
            return b + 1;
        }
        b->next = a->head, a->head = b;
    }
    void *p = (char *)(a->head + 1) + a->head->used;
    a->head->used += n, a->bytes += n;
    return p;
}

/* an array of n zeroed elements; NULL (and the arena failed) when out of memory, or when n is 0 */
#define SNAP_ARRAY(a, type, n) ((n) ? (type *)snap_alloc((a), sizeof(type) * (size_t)(n)) : (type *)NULL)

static inline const char *snap_str(SnapArena *a, const char *s) {
    if (!s) s = "";
    const size_t n = strlen(s) + 1;
    char *p = (char *)snap_alloc(a, n);
    if (!p) return "";
    memcpy(p, s, n);
    return p;
}

static inline void snap_arena_free(SnapArena *a) {
    for (SnapBlock *b = a->head; b;) {
        SnapBlock *next = b->next;
        free(b);
        b = next;
    }
    a->head = NULL;
}

typedef struct MapSnap {
    MkwVkMapSnapshot pub;   /* first: the pointer the renderer holds is this one's */
    SnapArena arena;        /* everything pub points to */
    uint32_t holds;         /* the renderer's acquires not yet released */
    int replaced;           /* no longer the current one: freed with the last release */
} MapSnap;

typedef struct {
    MapSnap *current;       /* NULL while loading, failed or off */
    int state;              /* HOS_MAP_* */
    char reason[160];       /* while FAILED */
    uint32_t generation;    /* of the last snapshot made */
} MapStore;

/* A snapshot of the reader's table held now (banc_scene, banc_entry), or NULL when out of memory. Every string is copied in; the
   generation is given at the publish. The lighting and the models are added by host/map_editor_light_snap.h */
static inline MapSnap *mapsnap_build(void) {
    const size_t n = banc_count();
    MapSnap *s = (MapSnap *)calloc(1, sizeof *s);
    if (!s) return NULL;
    SnapArena *a = &s->arena;
    MkwVkMapObject *objects = SNAP_ARRAY(a, MkwVkMapObject, n);
    s->pub.scene = snap_str(a, banc_scene());
    for (size_t i = 0; i < n && objects; i++) {
        const BancEntry *e = banc_entry(i);
        MkwVkMapObject *o = &objects[i];
        o->hash = e->hash;
        memcpy(o->position, e->translate, sizeof o->position);
        memcpy(o->rotation, e->rotate, sizeof o->rotation);
        memcpy(o->scale, e->scale, sizeof o->scale);
        o->actor = snap_str(a, e->actor ? e->actor->name : NULL);
        if (e->actor && e->actor->project && e->actor->model) {
            o->model_project = snap_str(a, e->actor->project);
            o->model_name = snap_str(a, e->actor->model);
        }
        o->list = e->list == BANC_DYNAMIC ? HOS_MAP_DYNAMIC : HOS_MAP_STATIC;
        o->has_model = e->actor && e->actor->model_file ? 1 : 0;
        o->object_class = (uint8_t)model_object_class(e->actor ? e->actor->name : "", o->has_model);
    }
    if (a->failed) return snap_arena_free(a), free(s), NULL;
    s->pub.count = (uint32_t)n;
    s->pub.objects = objects;
    return s;
}

/* A snapshot freed with everything it holds */
static inline void mapsnap_free(MapSnap *s) {
    if (!s) return;
    snap_arena_free(&s->arena);
    free(s);
}

/* The current snapshot dropped (a map is being read, or it failed, or the switch is off): the state and the reason are the
   caller's to set. Returns the snapshot to free now (NULL: none, or the renderer still holds it) */
static inline MapSnap *mapstore_retire(MapStore *st) {
    MapSnap *old = st->current;
    st->current = NULL;
    if (!old) return NULL;
    old->replaced = 1;
    return old->holds ? NULL : old;
}

/* A new map is asked for: no table until it is made */
static inline MapSnap *mapstore_loading(MapStore *st) {
    st->state = HOS_MAP_LOADING, st->reason[0] = 0;
    return mapstore_retire(st);
}

/* The table is made: the current one, and the old one to free as above */
static inline MapSnap *mapstore_publish(MapStore *st, MapSnap *fresh) {
    MapSnap *old = mapstore_retire(st);
    fresh->pub.generation = ++st->generation;
    st->current = fresh, st->state = HOS_MAP_LOADED, st->reason[0] = 0;
    return old;
}

static inline MapSnap *mapstore_fail(MapStore *st, const char *why) {
    MapSnap *old = mapstore_retire(st);
    st->state = HOS_MAP_FAILED;
    strncpy(st->reason, why, sizeof st->reason - 1), st->reason[sizeof st->reason - 1] = 0;
    return old;
}

/* The renderer's call: the state, and the current snapshot held (NULL unless LOADED) */
static inline int mapstore_acquire(MapStore *st, const MkwVkMapSnapshot **out, char *reason, int cap) {
    *out = NULL;
    const int state = st->state == HOS_MAP_OFF ? HOS_MAP_LOADING : st->state;   /* (the switch is on, no map asked for yet) */
    if (st->state == HOS_MAP_LOADED && st->current) st->current->holds++, *out = &st->current->pub;
    if (reason && cap > 0) {
        strncpy(reason, st->state == HOS_MAP_FAILED ? st->reason : "", (size_t)cap - 1);
        reason[cap - 1] = 0;
    }
    return state;
}

/* The renderer lets a snapshot go. Returns it when it is to be freed now */
static inline MapSnap *mapstore_release(MapStore *st, const MkwVkMapSnapshot *snapshot) {
    (void)st;
    MapSnap *s = (MapSnap *)snapshot;
    if (!s || !s->holds) return NULL;
    return --s->holds == 0 && s->replaced ? s : NULL;
}

/* ---- which map is wanted and which the worker took: the game's thread asks, one worker reads. The newest ask wins: a map left
   before its table was made is dropped when it is done ---- */
typedef struct {
    char wanted[80];   /* the last map asked for */
    char taken[80];    /* the last one the worker took up */
} MapWant;

/* The game's thread: the map's name, as it read it now. A new name drops the table at once (the state is LOADING till the worker's
   done); the same name changes nothing. Returns the snapshot to free, or NULL */
static inline MapSnap *mapstore_want(MapStore *st, MapWant *w, const char *scene) {
    if (!strcmp(w->wanted, scene)) return NULL;
    strncpy(w->wanted, scene, sizeof w->wanted - 1), w->wanted[sizeof w->wanted - 1] = 0;
    return mapstore_loading(st);
}

/* The worker: the next map to read, in out (at least 80 bytes). 0: nothing new */
static inline int mapstore_next(MapWant *w, char *out) {
    if (!strcmp(w->wanted, w->taken)) return 0;
    memcpy(w->taken, w->wanted, sizeof w->taken), memcpy(out, w->wanted, sizeof w->wanted);
    return 1;
}

/* The worker is done with a map: fresh is its snapshot, or NULL with why. Published only while that map is still the one wanted;
   otherwise dropped (a newer one is on its way). Returns the snapshot to free, which may be fresh itself */
static inline MapSnap *mapstore_done(MapStore *st, const MapWant *w, const char *scene, MapSnap *fresh, const char *why) {
    if (strcmp(w->wanted, scene)) return fresh;
    return fresh ? mapstore_publish(st, fresh) : mapstore_fail(st, why);
}
