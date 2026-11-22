/* Script mods' UI: a mod's own images, read and decoded on a thread of the host's. What it is and its rules: ui_images.h.

   The decoding thread (one, below normal priority, made at the first image any mod shows) takes the queued images in
   order: their file read from the mod's folder as a module is (modrt_read_file: no link, no name outside it, at most
   MODUI_IMAGE_FILE_BYTES), decoded to RGBA8 (host/png_decode.c, the texture packs' decoder: an untrusted file, every size
   checked), and the result put on the done list. The main thread takes the done list at its next frame and makes each
   image ready or failed there, so the state a snapshot reads changes only between snapshots. */
#include "ui_images.h"
#include "modrt_internal.h"
#include "../png_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include <windows.h>   /* (Windows' own, or host/posix's on Linux: SRWLOCK, CONDITION_VARIABLE, CreateThread) */

/* where its decoding is: made this frame, queued, being decoded, decoded (on the done list), back with the main thread */
enum { S_NEW, S_QUEUED, S_BUSY, S_DONE, S_SETTLED };

struct ModUiImage {
    ModUiImages *set;         /* its mod's, while its tree holds it; NULL after */
    int tree, snap;           /* its holders (main thread) */
    char *root, *path;        /* (copies: the thread reads them) */
    uint32_t id;
    uint8_t state;            /* MKWVK_UI_IMAGE_*, as snapshots show it (main thread) */
    uint8_t job;              /* S_* (under the lock) */
    uint8_t orphan;           /* nothing holds it, but the thread had it: freed when it comes back (under the lock) */
    uint8_t told;             /* its failure logged */
    uint32_t w, h;
    uint8_t *rgba;            /* READY: its pixels */
    size_t bytes;             /* READY: w * h * 4, counted in its set's bytes */
    char why[160];            /* FAILED: why */
    /* the thread's result (under the lock, S_DONE) */
    uint8_t *got;
    uint32_t got_w, got_h;
    struct ModUiImage *next;  /* on the queue or the done list */
    uint64_t snap_mark;       /* (the snapshot being built: snap_index is its index there) */
    int snap_index;
};

static SRWLOCK lock = SRWLOCK_INIT;
static CONDITION_VARIABLE work = CONDITION_VARIABLE_INIT;
static ModUiImage *queue, **queue_tail = &queue, *done;
static int thread_up, thread_failed, busy;
static int live;              /* images not freed: with none, modui_images_frame returns at once */
static ModUiImage **fresh;    /* images made since the last frame (S_NEW; NULL: freed since): queued at the next */
static int nfresh, capfresh;
static uint32_t next_id;

static void say(char *why, size_t cap, const char *fmt, const char *arg) {
    if (why && cap) snprintf(why, cap, fmt, arg);
}

int modui_image_path_ok(const char *p, char *why, size_t cap) {
    const size_t n = strlen(p);
    if (!n || n > MODUI_IMAGE_PATH) return say(why, cap, "an image's src is a path of 1 to 256 bytes in the mod's folder%s", ""), 0;
    for (const char *s = p; *s;) {
        const char *e = strchr(s, '/');
        const size_t k = e ? (size_t)(e - s) : strlen(s);
        if (!k || (k == 1 && s[0] == '.') || (k == 2 && s[0] == '.' && s[1] == '.'))
            return say(why, cap, "\"%.80s\": an image's src is a path inside the mod's folder (\"images/icon.png\": no "
                       "leading '/', no empty, \".\" or \"..\" part)", p), 0;
        for (size_t i = 0; i < k; i++) {
            const char c = s[i];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
                return say(why, cap, "\"%.80s\": an image's src is made of a-z, A-Z, 0-9, '.', '_', '-' and '/'", p), 0;
        }
        s += k + (e ? 1 : 0);
        if (e && !*s) return say(why, cap, "\"%.80s\" names a folder, not a PNG file", p), 0;
    }
    const char *dot = n >= 4 ? p + n - 4 : p;
    if (n < 5 || dot[0] != '.' || (dot[1] | 32) != 'p' || (dot[2] | 32) != 'n' || (dot[3] | 32) != 'g')
        return say(why, cap, "\"%.80s\": an image is a PNG file of the mod's (its name ends .png)", p), 0;
    return 1;
}

static void image_free(ModUiImage *img) {
    free(img->rgba);
    free(img->got);
    free(img->root);
    free(img->path);
    free(img);
    live--;
}

/* Nothing holds it any more: freed, or left for the thread to give back */
static void maybe_free(ModUiImage *img) {
    if (img->tree || img->snap) return;
    AcquireSRWLockExclusive(&lock);
    if (img->job == S_BUSY || img->job == S_DONE) {   /* (the thread has it, or it waits on the done list: freed there) */
        img->orphan = 1;
        ReleaseSRWLockExclusive(&lock);
        return;
    }
    if (img->job == S_QUEUED) {   /* (taken off the queue) */
        ModUiImage **at = &queue;
        while (*at && *at != img) at = &(*at)->next;
        if (*at) *at = img->next;
        queue_tail = &queue;
        while (*queue_tail) queue_tail = &(*queue_tail)->next;
    }
    ReleaseSRWLockExclusive(&lock);
    if (img->job == S_NEW)
        for (int i = 0; i < nfresh; i++)
            if (fresh[i] == img) fresh[i] = NULL;
    image_free(img);
}

ModUiImage *modui_image_get(ModUiImages *set, const char *path, char *why, size_t cap) {
    if (!modui_image_path_ok(path, why, cap)) return NULL;
    for (int i = 0; i < set->n; i++)
        if (!strcmp(set->list[i]->path, path)) {
            set->list[i]->tree++;
            return set->list[i];
        }
    if (set->n >= MODUI_IMAGES) {
        if (why && cap) snprintf(why, cap, "a mod may show %d image files at once (\"%.80s\" would be one more)", MODUI_IMAGES, path);
        return NULL;
    }
    if (nfresh == capfresh) {
        const int c = capfresh ? capfresh * 2 : 16;
        ModUiImage **g = (ModUiImage **)realloc(fresh, sizeof *g * (size_t)c);
        if (!g) return say(why, cap, "out of memory%s", ""), NULL;
        fresh = g, capfresh = c;
    }
    ModUiImage *img = (ModUiImage *)calloc(1, sizeof *img);
    if (!img || !(img->path = strdup(path)) || !(img->root = strdup(set->root ? set->root : ""))) {
        if (img) free(img->path), free(img->root);
        free(img);
        say(why, cap, "out of memory%s", "");
        return NULL;
    }
    img->set = set;
    img->tree = 1;
    img->id = ++next_id;
    img->state = MKWVK_UI_IMAGE_LOADING;
    img->job = S_NEW;
    img->snap_index = -1;
    set->list[set->n++] = img;
    fresh[nfresh++] = img;
    live++;
    return img;
}

void modui_image_hold(ModUiImage *img) {
    if (img) img->tree++;
}

static void leave_set(ModUiImage *img) {
    ModUiImages *set = img->set;
    if (!set) return;
    for (int i = 0; i < set->n; i++)
        if (set->list[i] == img) {
            set->list[i] = set->list[--set->n];
            break;
        }
    if (img->state == MKWVK_UI_IMAGE_READY) set->bytes -= img->bytes;
    img->set = NULL;
}

void modui_image_drop(ModUiImage *img) {
    if (!img || img->tree <= 0) return;
    if (--img->tree) return;
    leave_set(img);
    maybe_free(img);
}

void modui_image_snap_hold(ModUiImage *img) {
    if (img) img->snap++;
}

void modui_image_snap_drop(ModUiImage *img) {
    if (!img || img->snap <= 0) return;
    if (--img->snap) return;
    maybe_free(img);
}

void modui_image_view(const ModUiImage *img, MkwVkUiImage *out) {
    memset(out, 0, sizeof *out);
    out->id = img->id;
    out->state = img->state;
    if (img->state == MKWVK_UI_IMAGE_READY) out->w = img->w, out->h = img->h, out->rgba = img->rgba;
}

uint32_t modui_image_id(const ModUiImage *img) { return img ? img->id : 0; }

int *modui_image_snap_slot(ModUiImage *img, uint64_t mark) {
    if (img->snap_mark != mark) img->snap_mark = mark, img->snap_index = -1;
    return &img->snap_index;
}

void modui_images_gone(ModUiImages *set) {
    while (set->n) {
        ModUiImage *img = set->list[--set->n];
        if (img->state == MKWVK_UI_IMAGE_READY) set->bytes -= img->bytes;
        img->set = NULL;
        img->tree = 0;
        maybe_free(img);
    }
}

/* ---- the decoding thread ---- */

static void decode(ModUiImage *img, uint8_t **px, uint32_t *w, uint32_t *h, char *why, size_t cap) {
    *px = NULL, *w = *h = 0;
    size_t n = 0;
    char *file = img->root[0] ? modrt_read_file(img->root, img->path, MODUI_IMAGE_FILE_BYTES, &n, why, cap) : NULL;
    if (!img->root[0]) snprintf(why, cap, "the mod has no folder to read it from");
    if (!file) return;
    uint8_t *got = png_decode_rgba((const uint8_t *)file, n, MODUI_IMAGE_SIDE, w, h, why, cap);
    free(file);
    if (!got) return;
    if ((uint64_t)*w * *h * 4 > MODUI_IMAGE_BYTES) {
        snprintf(why, cap, "it is %u x %u pixels: an image may be at most %u bytes decoded (1024 x 1024, 2048 x 512)", *w, *h,
                 MODUI_IMAGE_BYTES);
        free(got);
        return;
    }
    *px = got;
}

static DWORD WINAPI decoder_main(void *arg) {
    (void)arg;
    AcquireSRWLockExclusive(&lock);
    for (;;) {
        ModUiImage *img = queue;
        if (!img) {
            SleepConditionVariableSRW(&work, &lock, INFINITE, 0);
            continue;
        }
        queue = img->next;
        if (!queue) queue_tail = &queue;
        img->job = S_BUSY;
        busy = 1;
        ReleaseSRWLockExclusive(&lock);
        uint8_t *px = NULL;
        uint32_t w = 0, h = 0;
        char why[160] = "";
        decode(img, &px, &w, &h, why, sizeof why);   /* (img's root and path never change while it is queued or busy) */
        AcquireSRWLockExclusive(&lock);
        img->got = px, img->got_w = w, img->got_h = h;
        if (!px) memcpy(img->why, why, sizeof why);
        img->job = S_DONE;
        img->next = done;
        done = img;
        busy = 0;
    }
    return 0;
}

/* (under the lock) the thread made, once: 1 when it runs */
static int thread_start(void) {
    if (thread_up) return 1;
    if (thread_failed) return 0;
    HANDLE t = CreateThread(NULL, (SIZE_T)256 << 10, decoder_main, NULL, 0, NULL);
    if (!t) {
        thread_failed = 1;
        return 0;
    }
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(t);
    thread_up = 1;
    return 1;
}

static void told(ModUiImage *img) {
    if (img->told++) return;
    hos_log_at(MODRT_LOG_WARN, "script runtime: %s: its image %s is not shown: %s", img->set && img->set->mod_id ?
               img->set->mod_id : "a mod", img->path, img->why);
}

int modui_images_frame(void) {
    if (!live) return 0;
    int changed = 0;
    /* the results */
    AcquireSRWLockExclusive(&lock);
    ModUiImage *got = done;
    done = NULL;
    ReleaseSRWLockExclusive(&lock);
    while (got) {
        ModUiImage *img = got;
        got = img->next;
        img->next = NULL;
        AcquireSRWLockExclusive(&lock);
        const int orphan = img->orphan;
        img->job = S_SETTLED;   /* (back with the main thread for good) */
        ReleaseSRWLockExclusive(&lock);
        if (orphan) {
            image_free(img);
            continue;
        }
        uint8_t *px = img->got;
        img->got = NULL;
        const size_t bytes = (size_t)img->got_w * img->got_h * 4;
        if (px && img->set && img->set->bytes + bytes > MODUI_IMAGES_BYTES) {
            snprintf(img->why, sizeof img->why, "the mod's images would come to %zu bytes decoded, over the %u a mod's may "
                     "(16 MiB)", img->set->bytes + bytes, MODUI_IMAGES_BYTES);
            free(px);
            px = NULL;
        }
        if (px) {
            img->rgba = px, img->w = img->got_w, img->h = img->got_h, img->bytes = bytes;
            img->state = MKWVK_UI_IMAGE_READY;
            if (img->set) img->set->bytes += bytes;
        } else {
            img->state = MKWVK_UI_IMAGE_FAILED;
            told(img);
        }
        changed = 1;
    }
    /* the new ones queued (in the order they were made) */
    if (nfresh) {
        AcquireSRWLockExclusive(&lock);
        const int up = thread_start();
        for (int i = 0; i < nfresh; i++) {
            ModUiImage *img = fresh[i];
            if (!img) continue;
            if (up) {
                img->job = S_QUEUED;
                img->next = NULL;
                *queue_tail = img;
                queue_tail = &img->next;
            } else {
                img->job = S_SETTLED;
                img->state = MKWVK_UI_IMAGE_FAILED;
                snprintf(img->why, sizeof img->why, "the host could not start its thread for images");
                changed = 1;
            }
        }
        if (up) WakeConditionVariable(&work);
        ReleaseSRWLockExclusive(&lock);
        for (int i = 0; i < nfresh; i++)
            if (fresh[i] && fresh[i]->state == MKWVK_UI_IMAGE_FAILED) told(fresh[i]);
        nfresh = 0;
    }
    return changed;
}

void modui_images_settle(void) {
    for (;;) {
        AcquireSRWLockExclusive(&lock);
        const int waiting = queue != NULL || busy;
        ReleaseSRWLockExclusive(&lock);
        if (!waiting) return;
        Sleep(1);
    }
}
