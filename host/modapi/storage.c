/* The module "longshot/storage" (Modding API spec 9.5, 9.6; host/modapi/longshot_api.h's lsapi_impl_store_*, the Store
   interface written once for its three bindings, and lsapi_impl_storage_save_slot, and the event storage.save.loaded): each script mod's
   own key-value data in three scopes, kept as files under the user folder (the folder the game keeps its saves and settings
   in: --user, else the data folder or the game folder's user/, host/hos_main.c), never inside the game's own save files.

     <user>/modstore/global/<owner>~<name>.json                    storage.global: with the mod
     <user>/modstore/profile/<list>/<owner>~<name>.json            storage.profile: with the mod list. <list> is "default",
                                                                   or "list-" and 16 hex digits of the FNV-1a hash of the
                                                                   path HOS_MODS_LIST names (the launcher's list of the
                                                                   instance: spec 5.4, decided 2026-11-19), with / for \.
                                                                   When profiles come, they are lists: nothing moves
     <user>/modstore/save/<user id>/slot_NN/<owner>~<name>.json    storage.save: with save slot NN of the save folder
                                                                   <user>/save/<user id> (the game's own: nn_fs.c)

   A file, one a mod and a scope (format 1; assets/modding/docs/storage.md#on-the-disk):

     {"format":1,"mod":"owner/name","modVersion":"1.2.0","scope":"save","slot":0,"dataVersion":3,"data":{
     "key":<the value's JSON>,
     ...
     }}

   (with "profile":"<the list's path, or default>" for a profile's). Keys are in byte order, one a line. "modVersion" is the
   mod's version that wrote it and "dataVersion" the mod's own number for its data's shape (Store's dataVersion and
   setDataVersion): a mod migrates its data itself, spec 9.6's migrate(from). A file from a newer version of the mod than the
   one running, or of a newer format, is refused for this run (NewerDataError) and never written over; a file that is not one is kept aside as
   <file>.bad and the scope starts empty, with a warning in the log.

   Threads. Every API call runs on the game's main thread at the acquire phase (where scripts run), and so does modstore_frame;
   the lock is for modstore_flush, which the game's close calls from its own thread. Writes never wait for the disk there:
   a write takes a snapshot of the scope (its entries are immutable and counted, so a snapshot is one pointer each, however
   big the values) and hands it to one writer thread, which makes the file's text and writes it whole or not at all
   (hos_atomic_write: <file>.hosnew written, flushed, moved over the file, the folder flushed). The main thread reads the disk
   only when it is bounded and expected: a mod's global and profile data when it starts (as the loader reads its modules),
   and the mods' data of a slot when the game loads that slot from its own disk (each file at most its quota and the keys'
   escapes: MODSTORE_FILE_MAX); a slot written this session is read from memory, never back from the disk.

   storage.save and the game's save moment. The working data of the playthrough is in memory. When the game asks for a save
   (MODSTORE_REQUEST) it is snapshotted; when the game has written that slot's progress.sav (MODSTORE_WRITTEN) the snapshot is
   committed to the slot and written. When the game reads a slot's progress.sav (MODSTORE_READ: a load, or going back to the
   last save), the working data becomes that slot's committed data: what changed since is dropped, as the game drops its own.
   On builds with the game.state feature, the title screen empties the working data (no playthrough). Each time the working
   data becomes a slot's (or none: a new game, the title screen) storage.save.loaded fires, between frame and update in
   that frame's acquire phase (modstore_fire_loaded, from the loader). The game's slot moments
   are seen at the file system (host/nn_fs.c), so a game that keeps a slot it read in memory and loads it again without
   reading it would not be seen: assets/modding/docs/storage.md says what a game run must confirm.

   Quotas (spec 12.6), checked before anything changes: storage.global 16 MB a mod, storage.profile 4 MB a mod and list,
   storage.save 4 MB a mod and slot, counted as each key's bytes and its value's JSON text; a value at most LSAPI_VALUE_BYTES
   (the thunks check it), a key 1 to 256 bytes, a scope at most 8192 keys. assets/modding/packages/mod-tools/lib/storage.js is the
   fake game's twin of all this; tests/test_modstore.py holds the two together and drives this file with a stub host. */
#include "hos_atomic_file.h"   /* (first: windows.h, or host/posix's) */

#include "modrt_internal.h"
#include "storage.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODSTORE_KEY_BYTES 256
#define MODSTORE_KEYS 8192
#define MODSTORE_GLOBAL_QUOTA ((size_t)16 << 20)
#define MODSTORE_PROFILE_QUOTA ((size_t)4 << 20)
#define MODSTORE_SAVE_QUOTA ((size_t)4 << 20)
/* a file's largest size: its quota, each key escaped at worst (6 bytes a byte) and each line's punctuation, and the header */
#define MODSTORE_FILE_MAX(quota) ((quota) + (size_t)MODSTORE_KEYS * (6 * MODSTORE_KEY_BYTES + 8) + 4096)
#define MODSTORE_FORMAT 1
#define MODSTORE_FLUSH_NS 1000000000LL   /* global and profile data is written this long after its last change */
#define MODSTORE_SLOTS 100               /* slot_00 to slot_99 */
#define MODSTORE_PATH 1024
#define MODSTORE_NOTES 64
#define MODSTORE_STAGED_MAX 4   /* (slots closed in one staged save before its Commit: the game writes one) */
#define MODSTORE_DATA_VERSION_MAX 2147483647LL

extern const char *hos_user_dir;   /* (host/nn_fs.c: --user's folder, set by host/hos_main.c) */
int hos_fs_save_root(char *out, size_t cap);   /* (host/nn_fs.c: the folder the game's saves are mounted from, the save
                                                  lock held when it answers 1) */
void hos_fs_save_end(void);                     /* (host/nn_fs.c: lets go of that hold) */

/* ---- entries: a key and its value's JSON text, immutable, shared by the working data and snapshots ---- */

typedef struct {
    int refs;
    uint32_t klen, vlen;
    char data[];   /* the key's bytes, then the value's JSON text */
} Ent;

#define EKEY(e) ((e)->data)
#define EVAL(e) ((e)->data + (e)->klen)
#define ESIZE(e) ((size_t)(e)->klen + (e)->vlen)

static Ent *ent_new(const char *k, size_t kl, const char *v, size_t vl) {
    Ent *e = (Ent *)malloc(sizeof *e + kl + vl);
    if (!e) return NULL;
    e->refs = 1, e->klen = (uint32_t)kl, e->vlen = (uint32_t)vl;
    memcpy(e->data, k, kl);
    memcpy(e->data + kl, v, vl);
    return e;
}
static void ent_ref(Ent *e) { __atomic_add_fetch(&e->refs, 1, __ATOMIC_RELAXED); }
static void ent_unref(Ent *e) {
    if (e && __atomic_sub_fetch(&e->refs, 1, __ATOMIC_ACQ_REL) == 0) free(e);
}

/* One scope's data: entries sorted by key (bytes), what they add up to, its data version, the version that wrote it */
typedef struct {
    Ent **v;
    int n, cap;
    size_t bytes;
    int64_t data_version;
    uint32_t ver[3];
} Data;

static void data_free(Data *d) {
    for (int i = 0; i < d->n; i++) ent_unref(d->v[i]);
    free(d->v);
    memset(d, 0, sizeof *d);
}

/* dst becomes a copy of src (its entries shared): 0 out of memory, dst then empty */
static int data_copy(Data *dst, const Data *src) {
    Data c = *src;
    c.v = NULL, c.cap = c.n;
    if (src->n && !(c.v = (Ent **)malloc(sizeof *c.v * (size_t)src->n))) {
        memset(dst, 0, sizeof *dst);
        return 0;
    }
    for (int i = 0; i < src->n; i++) ent_ref(c.v[i] = src->v[i]);
    *dst = c;
    return 1;
}

static int key_cmp(const char *a, size_t al, const char *b, size_t bl) {
    const int c = memcmp(a, b, al < bl ? al : bl);
    return c ? c : al < bl ? -1 : al > bl ? 1 : 0;
}

/* The index of key, or -(where it would go) - 1 */
static int data_find(const Data *d, const char *k, size_t kl) {
    int lo = 0, hi = d->n;
    while (lo < hi) {
        const int mid = lo + (hi - lo) / 2;
        const int c = key_cmp(EKEY(d->v[mid]), d->v[mid]->klen, k, kl);
        if (!c) return mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -lo - 1;
}

/* e in its place, over the entry of the same key: 0 out of memory (e not taken) */
static int data_put(Data *d, Ent *e) {
    const int at = data_find(d, EKEY(e), e->klen);
    if (at >= 0) {
        d->bytes = d->bytes - ESIZE(d->v[at]) + ESIZE(e);
        ent_unref(d->v[at]);
        d->v[at] = e;
        return 1;
    }
    if (d->n == d->cap) {
        const int cap = d->cap ? d->cap * 2 : 16;
        Ent **grown = (Ent **)realloc(d->v, sizeof *grown * (size_t)cap);
        if (!grown) return 0;
        d->v = grown, d->cap = cap;
    }
    const int pos = -at - 1;
    memmove(d->v + pos + 1, d->v + pos, sizeof *d->v * (size_t)(d->n - pos));
    d->v[pos] = e;
    d->n++;
    d->bytes += ESIZE(e);
    return 1;
}

static int data_remove(Data *d, const char *k, size_t kl) {
    const int at = data_find(d, k, kl);
    if (at < 0) return 0;
    d->bytes -= ESIZE(d->v[at]);
    ent_unref(d->v[at]);
    memmove(d->v + at, d->v + at + 1, sizeof *d->v * (size_t)(d->n - at - 1));
    d->n--;
    return 1;
}

/* ---- the stores: one a mod, kept for the session (a mod stopped and started again finds its data as it was) ---- */

enum { SC_GLOBAL, SC_PROFILE, SC_SAVE, SC_COUNT };
static const char *const scope_names[SC_COUNT] = {"global", "profile", "save"};
static const size_t quotas[SC_COUNT] = {MODSTORE_GLOBAL_QUOTA, MODSTORE_PROFILE_QUOTA, MODSTORE_SAVE_QUOTA};

typedef struct {
    Data d;
    int refused;          /* NewerDataError: its file is a newer version's (or format's), kept as it is and never written */
    char why[200];        /* (the message) */
    char ver[48];         /* (the error's version: the mod version that wrote it, or what stands for it) */
    int dirty;            /* global, profile: changed since it was handed to the writer */
    int64_t changed_at;
    int touched;          /* save: worth writing at a commit (it has data, it came from a file, or it was changed) */
} Scope;

typedef struct {
    char *id;
    char file[160];       /* "<owner>~<name>.json" */
    uint32_t ver[3];
    int attached;         /* started by the loader, with its version; the direct runs of tests are not */
    Scope sc[SC_COUNT];   /* [SC_SAVE]: the playthrough's working data */
    Data pending;         /* storage.save as it was at the game's save request */
    int has_pending;
    struct {              /* a staged save's close (MODSTORE_STAGED): what its Commit commits to the slot; slot -1 unused */
        int slot, refused, touched;
        Data d;
    } staged[MODSTORE_STAGED_MAX];
    Data base;            /* the committed data of slot base_slot, as on the disk or about to be */
    int base_slot, base_refused;
    char base_why[200], base_ver[48];
    lsapi_str *keys;      /* keys()'s result, valid until the next call */
    int keys_cap;
} Store;

static Store **stores;
static int nstores, capstores;
static SRWLOCK lock = SRWLOCK_INIT;   /* the stores, for modstore_flush from the close's thread */
static int watching;                   /* a mod started: the file system's notes are wanted */
static int cur_slot = -1;              /* the playthrough's slot: loaded or last saved; -1 none */
static int title_was;                  /* (game.state's title, at the last frame) */
static int title_seen;                 /* (the title screen was reached once: before it, at boot, no playthrough is open) */
static int loaded_pending;             /* storage.save's data became a slot's (or none) since the last firing */
static unsigned save_serial;           /* each time the working data became a slot's (or none): settings.c's save scope */
static int loaded_slot = -1;

static void put_ver(char *out, size_t cap, const uint32_t v[3]) { snprintf(out, cap, "%u.%u.%u", v[0], v[1], v[2]); }

static int ver_cmp(const uint32_t a[3], const uint32_t b[3]) {
    for (int i = 0; i < 3; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return 0;
}

/* ---- paths ---- */

static void slash(char *p) {
    for (; *p; p++)
        if (*p == '\\') *p = '/';
}

static int root_dir(char *out, size_t cap) {
    const char *user = hos_user_dir && *hos_user_dir ? hos_user_dir : "user";
    return (size_t)snprintf(out, cap, "%s/modstore", user) < cap;
}

/* the profile's folder name and what it stands for (the list's path, or "default") */
static void profile_key(char *key, size_t kcap, char *label, size_t lcap) {
    const char *list = getenv("HOS_MODS_LIST");
    if (!list || !*list) {
        snprintf(key, kcap, "default");
        snprintf(label, lcap, "default");
        return;
    }
    snprintf(label, lcap, "%s", list);
    slash(label);
    uint64_t h = 0xcbf29ce484222325ULL;   /* FNV-1a 64 */
    for (const unsigned char *p = (const unsigned char *)label; *p; p++) h = (h ^ *p) * 0x100000001b3ULL;
    snprintf(key, kcap, "list-%016llx", (unsigned long long)h);
}

/* the save folder's last part (the user id), or "default" before the game mounted its saves */
static void save_user(char *out, size_t cap) {
    char root[MODSTORE_PATH];
    if (!hos_fs_save_root(root, sizeof root)) {
        snprintf(out, cap, "default");
        return;
    }
    hos_fs_save_end();   /* (only the name is wanted: held on, the game's next save open would wait for it for ever) */
    slash(root);
    size_t n = strlen(root);
    while (n && root[n - 1] == '/') root[--n] = 0;
    const char *b = strrchr(root, '/');
    snprintf(out, cap, "%s", b ? b + 1 : root);
}

static int scope_path(const Store *s, int sc, int slot, char *out, size_t cap) {
    char root[MODSTORE_PATH], part[160];
    if (!root_dir(root, sizeof root)) return 0;
    switch (sc) {
    case SC_GLOBAL: return (size_t)snprintf(out, cap, "%s/global/%s", root, s->file) < cap;
    case SC_PROFILE: {
        char label[MODSTORE_PATH];
        profile_key(part, sizeof part, label, sizeof label);
        return (size_t)snprintf(out, cap, "%s/profile/%s/%s", root, part, s->file) < cap;
    }
    default:
        save_user(part, sizeof part);
        return (size_t)snprintf(out, cap, "%s/save/%s/slot_%02d/%s", root, part, slot, s->file) < cap;
    }
}

static int slot_dir(int slot, char *out, size_t cap) {
    char root[MODSTORE_PATH], user[160];
    if (!root_dir(root, sizeof root)) return 0;
    save_user(user, sizeof user);
    return (size_t)snprintf(out, cap, "%s/save/%s/slot_%02d", root, user, slot) < cap;
}

/* every folder above path made */
static void make_parents(const char *path) {
    char p[MODSTORE_PATH];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/' || *c == '\\') {
            const char keep = *c;
            *c = 0;
            if (!(c > p && c[-1] == ':')) CreateDirectoryA(p, NULL);   /* (not a drive's "C:") */
            *c = keep;
        }
}

/* ---- JSON: the file's text ---- */

typedef struct {
    char *p;
    size_t n, cap;
    int oom;
} Buf;

static void put(Buf *b, const char *s, size_t n) {
    if (b->oom) return;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + n) cap *= 2;
        char *g = (char *)realloc(b->p, cap);
        if (!g) {
            b->oom = 1;
            return;
        }
        b->p = g, b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }

/* a JSON string of UTF-8 text (already well-formed) */
static void put_string(Buf *b, const char *s, size_t n) {
    put(b, "\"", 1);
    size_t run = 0;
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        char esc[8];
        if (c == '"' || c == '\\') snprintf(esc, sizeof esc, "\\%c", c);
        else if (c == '\n') snprintf(esc, sizeof esc, "\\n");
        else if (c == '\t') snprintf(esc, sizeof esc, "\\t");
        else if (c == '\r') snprintf(esc, sizeof esc, "\\r");
        else snprintf(esc, sizeof esc, "\\u%04x", c);
        put(b, s + run, i - run);
        puts_(b, esc);
        run = i + 1;
    }
    put(b, s + run, n - run);
    put(b, "\"", 1);
}

static char *file_text(const char *mod, const uint32_t ver[3], int sc, int slot, const char *profile, const Data *d,
                       size_t *len) {
    Buf b = {NULL, 0, 0, 0};
    char head[96], v[48];
    put_ver(v, sizeof v, ver);
    snprintf(head, sizeof head, "{\"format\":%d,\"mod\":", MODSTORE_FORMAT);
    puts_(&b, head);
    put_string(&b, mod, strlen(mod));
    puts_(&b, ",\"modVersion\":");
    put_string(&b, v, strlen(v));
    snprintf(head, sizeof head, ",\"scope\":\"%s\"", scope_names[sc]);
    puts_(&b, head);
    if (sc == SC_SAVE) {
        snprintf(head, sizeof head, ",\"slot\":%d", slot);
        puts_(&b, head);
    }
    if (sc == SC_PROFILE) {
        puts_(&b, ",\"profile\":");
        put_string(&b, profile, strlen(profile));
    }
    snprintf(head, sizeof head, ",\"dataVersion\":%lld,\"data\":{", (long long)d->data_version);
    puts_(&b, head);
    for (int i = 0; i < d->n; i++) {
        put(&b, i ? ",\n" : "\n", i ? 2 : 1);
        put_string(&b, EKEY(d->v[i]), d->v[i]->klen);
        put(&b, ":", 1);
        put(&b, EVAL(d->v[i]), d->v[i]->vlen);
    }
    puts_(&b, d->n ? "\n}}\n" : "}}\n");
    if (b.oom) {
        free(b.p);
        return NULL;
    }
    *len = b.n;
    return b.p;
}

/* ---- JSON: reading a file ---- */

static size_t ws(const char *p, size_t n, size_t i) {
    while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r')) i++;
    return i;
}

static unsigned hex4(const char *p) {
    unsigned u = 0;
    for (int k = 0; k < 4; k++) {
        const char h = p[k];
        u = u * 16 + (unsigned)(h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h - 'A' + 10);
    }
    return u;
}

/* A JSON string (checked by lsapi_json_scan already: escapes whole, surrogates paired) decoded into out: its length, or -1
   when it does not fit */
static long decode_string(const char *p, size_t n, char *out, size_t cap) {
    size_t o = 0;
    if (n < 2) return -1;
    for (size_t i = 1; i < n - 1;) {
        unsigned u;
        if (p[i] != '\\') {
            if (o >= cap) return -1;
            out[o++] = p[i++];
            continue;
        }
        const char c = p[i + 1];
        if (c != 'u') {
            if (o >= cap) return -1;
            out[o++] = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
            i += 2;
            continue;
        }
        u = hex4(p + i + 2);
        i += 6;
        if (u >= 0xD800 && u <= 0xDBFF) {   /* (its low surrogate follows: the scan checked) */
            u = 0x10000 + ((u - 0xD800) << 10) + (hex4(p + i + 2) - 0xDC00);
            i += 6;
        }
        char e[4];
        size_t m;
        if (u < 0x80) e[0] = (char)u, m = 1;
        else if (u < 0x800) e[0] = (char)(0xC0 | u >> 6), e[1] = (char)(0x80 | (u & 63)), m = 2;
        else if (u < 0x10000)
            e[0] = (char)(0xE0 | u >> 12), e[1] = (char)(0x80 | (u >> 6 & 63)), e[2] = (char)(0x80 | (u & 63)), m = 3;
        else
            e[0] = (char)(0xF0 | u >> 18), e[1] = (char)(0x80 | (u >> 12 & 63)), e[2] = (char)(0x80 | (u >> 6 & 63)),
            e[3] = (char)(0x80 | (u & 63)), m = 4;
        if (o + m > cap) return -1;
        memcpy(out + o, e, m);
        o += m;
    }
    return (long)o;
}

/* A whole number's text (JSON) within lo..hi: 1 with it */
static int whole(const char *p, size_t n, int64_t lo, int64_t hi, int64_t *out) {
    char t[32];
    if (!n || n >= sizeof t) return 0;
    memcpy(t, p, n);
    t[n] = 0;
    char *end;
    errno = 0;
    const long long v = strtoll(t, &end, 10);
    if (*end || errno || v < lo || v > hi) return 0;
    *out = v;
    return 1;
}

typedef struct {
    Data d;
    int64_t format;
    int has_ver;
} Parsed;

/* A file's text into its data: 1, or 0 with why (not a file of ours) */
/* A file's "format", read before anything else of it (-1: none found, or not a JSON object): a newer format's file may
   have a shape this reader does not know, and is refused as newer, never put aside as not a storage file */
static int64_t format_of(const char *t, size_t n) {
    size_t i = ws(t, n, 0);
    if (i >= n || t[i] != '{' || !lsapi_json_scan(t + i, n - i, LSAPI_VALUE_DEPTH + 2)) return -1;
    i = ws(t, n, i + 1);
    while (i < n && t[i] != '}') {
        char name[32];
        const size_t kl = lsapi_json_scan(t + i, n - i, 1);
        if (!kl) return -1;
        const long nl = decode_string(t + i, kl, name, sizeof name - 1);
        i = ws(t, n, ws(t, n, i + kl) + 1);   /* (past the ':') */
        const size_t vl = lsapi_json_scan(t + i, n - i, LSAPI_VALUE_DEPTH + 1);
        if (!vl) return -1;
        int64_t f;
        if (nl == 6 && !memcmp(name, "format", 6)) return whole(t + i, vl, 0, INT64_MAX / 2, &f) ? f : -1;
        i = ws(t, n, i + vl);
        if (i < n && t[i] == ',') i = ws(t, n, i + 1);
    }
    return -1;
}

static int parse_file(const char *t, size_t n, size_t quota, Parsed *out, char *why, size_t why_cap) {
    memset(out, 0, sizeof *out);
    size_t i = ws(t, n, 0);
    const size_t len = lsapi_json_scan(t + i, n - i, LSAPI_VALUE_DEPTH + 2);
    if (!len || ws(t, n, i + len) != n || t[i] != '{') {
        snprintf(why, why_cap, "it is not a JSON object");
        return 0;
    }
    int has_format = 0, has_data = 0;
    i = ws(t, n, i + 1);
    while (i < n && t[i] != '}') {
        char name[32];
        const size_t kl = lsapi_json_scan(t + i, n - i, 1);
        const long nl = decode_string(t + i, kl, name, sizeof name - 1);
        i = ws(t, n, ws(t, n, i + kl) + 1);   /* (past the ':') */
        const size_t vl = lsapi_json_scan(t + i, n - i, LSAPI_VALUE_DEPTH + 1);
        const char *v = t + i;
        if (nl >= 0) name[nl] = 0;
        else name[0] = 0;
        int64_t num;
        if (!strcmp(name, "format")) {
            if (!whole(v, vl, 0, 1000000, &out->format)) return snprintf(why, why_cap, "its \"format\" is not a number"), 0;
            has_format = 1;
        } else if (!strcmp(name, "modVersion")) {
            char ver[48];
            const long l = v[0] == '"' ? decode_string(v, vl, ver, sizeof ver - 1) : -1;
            unsigned a, b, c;
            if (l < 0 || (ver[l] = 0, sscanf(ver, "%u.%u.%u", &a, &b, &c) != 3))
                return snprintf(why, why_cap, "its \"modVersion\" is not a version"), 0;
            out->d.ver[0] = a, out->d.ver[1] = b, out->d.ver[2] = c;
            out->has_ver = 1;
        } else if (!strcmp(name, "dataVersion")) {
            if (!whole(v, vl, 0, MODSTORE_DATA_VERSION_MAX, &num))
                return snprintf(why, why_cap, "its \"dataVersion\" is not a number"), 0;
            out->d.data_version = num;
        } else if (!strcmp(name, "data")) {
            if (v[0] != '{') return snprintf(why, why_cap, "its \"data\" is not an object"), 0;
            has_data = 1;
            size_t j = ws(v, vl, 1);
            while (j < vl && v[j] != '}') {
                char key[MODSTORE_KEY_BYTES];
                const size_t ekl = lsapi_json_scan(v + j, vl - j, 1);
                const long kln = decode_string(v + j, ekl, key, sizeof key);
                /* (the empty key is the save flags', FLAGS_KEY: no mod's key can be it) */
                if (kln < 0) return snprintf(why, why_cap, "a key of its \"data\" is longer than %d bytes",
                                             MODSTORE_KEY_BYTES), 0;
                j = ws(v, vl, ws(v, vl, j + ekl) + 1);
                const size_t evl = lsapi_json_scan(v + j, vl - j, LSAPI_VALUE_DEPTH);
                if (!evl || evl > (size_t)LSAPI_VALUE_BYTES)
                    return snprintf(why, why_cap, "the value of \"%.*s\" is deeper or bigger than a value may be",
                                    (int)(kln > 40 ? 40 : kln), key), 0;
                if (out->d.n >= MODSTORE_KEYS) return snprintf(why, why_cap, "it has more than %d keys", MODSTORE_KEYS), 0;
                Ent *e = ent_new(key, (size_t)kln, v + j, evl);
                if (!e || !data_put(&out->d, e)) {   /* (a key twice: the later one counts, as JSON.parse has it) */
                    free(e);
                    return snprintf(why, why_cap, "out of memory"), 0;
                }
                j = ws(v, vl, j + evl);
                if (j < vl && v[j] == ',') j = ws(v, vl, j + 1);
            }
        }   /* (other keys: "mod", "scope", "slot", "profile" are for people; unknown ones are a newer format's) */
        i = ws(t, n, i + vl);
        if (i < n && t[i] == ',') i = ws(t, n, i + 1);
    }
    if (!has_format || !has_data) {
        snprintf(why, why_cap, "it has no \"%s\"", has_format ? "data" : "format");
        return 0;
    }
    (void)quota;   /* (a file over its quota is read: changes that grow it are refused until it is under) */
    return 1;
}

/* A file read whole into buf (malloc'd, NUL after it): 1; 0 with *missing when there is none; 0 otherwise (why) */
static char *read_whole(const char *path, size_t max, size_t *len, int *missing, char *why, size_t why_cap) {
    *missing = 0;
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        *missing = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
        snprintf(why, why_cap, "it cannot be opened (error %lu)", (unsigned long)e);
        return NULL;
    }
    LARGE_INTEGER size;
    char *buf = NULL;
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || (uint64_t)size.QuadPart > max) {
        snprintf(why, why_cap, "it is bigger than its quota allows (%zu bytes)", max);
    } else if (!(buf = (char *)malloc((size_t)size.QuadPart + 1))) {
        snprintf(why, why_cap, "out of memory");
    } else {
        size_t got = 0;
        while (got < (size_t)size.QuadPart) {
            DWORD n = 0;
            const size_t want = (size_t)size.QuadPart - got;
            if (!ReadFile(h, buf + got, (DWORD)(want > 0x40000000 ? 0x40000000 : want), &n, NULL) || !n) break;
            got += n;
        }
        if (got != (size_t)size.QuadPart) {
            snprintf(why, why_cap, "it could not be read whole");
            free(buf);
            buf = NULL;
        } else {
            buf[got] = 0;
            *len = got;
        }
    }
    CloseHandle(h);
    return buf;
}

/* A scope's file into scope (empty when there is none). A newer version's or format's is refused (kept, never written); one
   that is not ours is put aside as <file>.bad. Logged */
static void load_file(Store *s, int sc, const char *path, Data *into, int *refused, char *refused_why, size_t why_cap,
                      char *refused_ver, int *existed) {
    char why[200];
    size_t len = 0;
    int missing = 0;
    memset(into, 0, sizeof *into);
    *refused = 0, *existed = 0;
    snprintf(refused_ver, 48, "unknown");
    char *text = read_whole(path, MODSTORE_FILE_MAX(quotas[sc]), &len, &missing, why, sizeof why);
    if (!text) {
        if (!missing) {
            hos_log_at(MODRT_LOG_WARN, "mod storage: %s: storage.%s cannot be read (%s): it is kept, and not used or written "
                       "this session", s->id, scope_names[sc], why);
            *refused = 1;
            snprintf(refused_why, why_cap, "its data cannot be read (%s): it is kept as it is", why);
        }
        return;
    }
    *existed = 1;
    const int64_t format = format_of(text, len);
    if (format > MODSTORE_FORMAT) {   /* (before its shape: a newer format's is kept as it is, whatever it holds) */
        free(text);
        *refused = 1;
        snprintf(refused_why, why_cap, "its data was written by a newer Longshot (storage format %lld): it is kept as it is and "
                 "not read (update Longshot)", (long long)format);
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: storage.%s: %s", s->id, scope_names[sc], refused_why);
        return;
    }
    Parsed p;
    if (!parse_file(text, len, quotas[sc], &p, why, sizeof why)) {
        data_free(&p.d);
        char bad[MODSTORE_PATH + 8];
        snprintf(bad, sizeof bad, "%s.bad", path);
        const int moved = MoveFileExA(path, bad, MOVEFILE_REPLACE_EXISTING);
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: %s is not a storage file (%s): %s, and storage.%s starts empty", s->id,
                   path, why, moved ? "kept aside as .bad" : "left where it is (it could not be moved aside)",
                   scope_names[sc]);
        if (!moved) {   /* (never written over) */
            *refused = 1;
            snprintf(refused_why, why_cap, "its file is not one Longshot can read (%s)", why);
        }
        free(text);
        return;
    }
    free(text);
    char have[48], mine[48];
    put_ver(have, sizeof have, p.d.ver);
    put_ver(mine, sizeof mine, s->ver);
    if (p.has_ver) snprintf(refused_ver, 48, "%s", have);
    if (p.format > MODSTORE_FORMAT) {
        snprintf(refused_why, why_cap, "its data was written by a newer Longshot (storage format %lld): it is kept as it is and "
                 "not read (update Longshot)", (long long)p.format);
    } else if (s->attached && p.has_ver && ver_cmp(p.d.ver, s->ver) > 0) {
        snprintf(refused_why, why_cap, "its data was written by version %s of this mod, newer than the %s running: it is "
                 "kept as it is and not read (update the mod)", have, mine);
    } else {
        *into = p.d;
        return;
    }
    data_free(&p.d);
    *refused = 1;
    hos_log_at(MODRT_LOG_WARN, "mod storage: %s: storage.%s: %s", s->id, scope_names[sc], refused_why);
}

/* ---- the writer ---- */

enum { JOB_WRITE, JOB_DELETE_DIR, JOB_DELETE_FILE };

typedef struct Job {
    struct Job *next;
    int kind;
    char path[MODSTORE_PATH];
    /* JOB_WRITE */
    Data d;
    char *mod;
    uint32_t ver[3];
    int sc, slot;
    char profile[MODSTORE_PATH];
} Job;

static SRWLOCK q_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE q_work = CONDITION_VARIABLE_INIT, q_done = CONDITION_VARIABLE_INIT;
static Job *q_head, *q_tail, *q_current;
static int writer_started;

static void job_free(Job *j) {
    data_free(&j->d);
    free(j->mod);
    free(j);
}

static void delete_dir(const char *dir) {
    char pat[MODSTORE_PATH + 4], sub[MODSTORE_PATH + 260];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s/*", dir);
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            snprintf(sub, sizeof sub, "%s/%s", dir, fd.cFileName);
            /* (only the mods' files are here; a folder or a link is not ours and is left, the link never followed) */
            if (!(fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) DeleteFileA(sub);
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryA(dir);
}

static void run_job(Job *j) {
    if (j->kind == JOB_DELETE_DIR) {
        delete_dir(j->path);
        return;
    }
    if (j->kind == JOB_DELETE_FILE) {   /* (none there is no error: most saves of a mod that keeps nothing) */
        DeleteFileA(j->path);
        return;
    }
    size_t len = 0;
    char *text = file_text(j->mod, j->ver, j->sc, j->slot, j->profile, &j->d, &len);
    make_parents(j->path);
    if (!text || !hos_atomic_write(j->path, text, len))
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: %s could not be written%s: the last copy on the disk stays", j->mod,
                   j->path, text ? "" : " (out of memory)");
    free(text);
}

static DWORD WINAPI writer_main(void *arg) {
    (void)arg;
    for (;;) {
        AcquireSRWLockExclusive(&q_lock);
        while (!q_head) SleepConditionVariableSRW(&q_work, &q_lock, INFINITE, 0);
        Job *j = q_head;
        q_head = j->next;
        if (!q_head) q_tail = NULL;
        q_current = j;
        ReleaseSRWLockExclusive(&q_lock);
        run_job(j);
        AcquireSRWLockExclusive(&q_lock);
        q_current = NULL;
        WakeAllConditionVariable(&q_done);
        ReleaseSRWLockExclusive(&q_lock);
        job_free(j);
    }
    return 0;
}

/* path is inside dir (a slot's folder) */
static int under(const char *path, const char *dir) {
    const size_t n = strlen(dir);
    return !strncmp(path, dir, n) && path[n] == '/';
}

/* A job to the writer: a write over a queued write of the same file (with no delete of its folder after it) replaces it */
static void enqueue(Job *j) {
    AcquireSRWLockExclusive(&q_lock);
    if (!writer_started) {
        HANDLE t = CreateThread(NULL, 256u << 10, writer_main, NULL, 0, NULL);
        if (t) {
            CloseHandle(t);
            writer_started = 1;
        }
    }
    if (!writer_started) {   /* (no thread: written here, as a last resort, rather than lost) */
        ReleaseSRWLockExclusive(&q_lock);
        hos_log_at(MODRT_LOG_WARN, "mod storage: the writer thread could not start: writing on this thread");
        run_job(j);
        job_free(j);
        return;
    }
    if (j->kind == JOB_WRITE) {
        Job *same = NULL;
        for (Job *q = q_head; q; q = q->next) {
            if (q->kind == JOB_WRITE && !strcmp(q->path, j->path)) same = q;
            else if (q->kind == JOB_DELETE_DIR && under(j->path, q->path)) same = NULL;
            else if (q->kind == JOB_DELETE_FILE && !strcmp(q->path, j->path)) same = NULL;   /* (the write stays after it) */
        }
        if (same) {
            Job *next = same->next;
            data_free(&same->d);
            free(same->mod);
            *same = *j;
            same->next = next;
            free(j);
            ReleaseSRWLockExclusive(&q_lock);
            return;
        }
    }
    j->next = NULL;
    if (q_tail) q_tail->next = j;
    else q_head = j;
    q_tail = j;
    WakeConditionVariable(&q_work);
    ReleaseSRWLockExclusive(&q_lock);
}

/* What the writer will leave in path, when a job for it waits or runs: 1 with a copy of its data (a write), -1 (a delete of
   its folder: no file), 0 nothing waits (the disk has it) */
static int peek_queue(const char *path, Data *out) {
    int found = 0;
    AcquireSRWLockExclusive(&q_lock);
    Job *list[2] = {q_current, q_head};
    for (int k = 0; k < 2; k++)
        for (Job *q = list[k]; q; q = k ? q->next : NULL) {
            if (q->kind == JOB_WRITE && !strcmp(q->path, path)) {
                if (found > 0) data_free(out);
                found = data_copy(out, &q->d) ? 1 : 0;
            } else if ((q->kind == JOB_DELETE_DIR && under(path, q->path)) ||
                       (q->kind == JOB_DELETE_FILE && !strcmp(q->path, path))) {
                if (found > 0) data_free(out);
                found = -1;
            }
        }
    ReleaseSRWLockExclusive(&q_lock);
    return found;
}

static void write_scope(Store *s, int sc, int slot, Data *snap) {
    Job *j = (Job *)calloc(1, sizeof *j);
    if (!j || !(j->mod = strdup(s->id)) || !scope_path(s, sc, slot, j->path, sizeof j->path)) {
        if (j) free(j->mod);
        free(j);
        data_free(snap);
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: storage.%s could not be handed to the writer", s->id, scope_names[sc]);
        return;
    }
    j->kind = JOB_WRITE;
    j->d = *snap;
    memset(snap, 0, sizeof *snap);
    memcpy(j->ver, s->ver, sizeof j->ver);
    j->d.ver[0] = s->ver[0], j->d.ver[1] = s->ver[1], j->d.ver[2] = s->ver[2];
    j->sc = sc, j->slot = slot;
    if (sc == SC_PROFILE) {
        char key[160];
        profile_key(key, sizeof key, j->profile, sizeof j->profile);
    }
    enqueue(j);
}

/* ---- the stores ---- */

static Store *store_find(const char *id) {
    for (int i = 0; i < nstores; i++)
        if (!strcmp(stores[i]->id, id)) return stores[i];
    return NULL;
}

/* The slot's committed data into s->base (from memory, the writer's queue or the disk) */
static void load_base(Store *s, int slot) {
    if (s->base_slot == slot) return;
    data_free(&s->base);
    s->base_slot = slot, s->base_refused = 0, s->base_why[0] = 0;
    char path[MODSTORE_PATH];
    if (!scope_path(s, SC_SAVE, slot, path, sizeof path)) return;
    const int q = peek_queue(path, &s->base);
    if (q) {
        if (q < 0) memset(&s->base, 0, sizeof s->base);
        return;
    }
    int existed;
    load_file(s, SC_SAVE, path, &s->base, &s->base_refused, s->base_why, sizeof s->base_why, s->base_ver, &existed);
}

/* storage.save becomes slot's committed data (the game loaded it) */
static void work_from_slot(Store *s, int slot) {
    Scope *w = &s->sc[SC_SAVE];
    if (s->has_pending) data_free(&s->pending), s->has_pending = 0;
    data_free(&w->d);
    load_base(s, slot);
    w->refused = s->base_refused;
    snprintf(w->why, sizeof w->why, "%s", s->base_why);
    snprintf(w->ver, sizeof w->ver, "%s", s->base_ver);
    if (!w->refused && !data_copy(&w->d, &s->base))
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: out of memory: storage.save starts empty", s->id);
    w->touched = w->d.n > 0 || w->d.data_version != 0;
}

static void work_empty(Store *s) {
    Scope *w = &s->sc[SC_SAVE];
    if (s->has_pending) data_free(&s->pending), s->has_pending = 0;
    data_free(&w->d);
    w->refused = 0, w->why[0] = 0, w->touched = 0;
}

/* Whether a file name is one of Windows' device names before its first '.' (con, prn, aux, nul, com1-9, lpt1-9, any case):
   such a name opens the device, with any extension, on every Windows */
static int device_name(const char *name) {
    size_t n = 0;
    char stem[8];
    for (; name[n] && name[n] != '.' && n < sizeof stem - 1; n++) stem[n] = (char)(name[n] >= 'A' && name[n] <= 'Z' ? name[n] + 32 : name[n]);
    if (name[n] && name[n] != '.') return 0;   /* (longer than any) */
    stem[n] = 0;
    static const char *const fixed[] = {"con", "prn", "aux", "nul"};
    for (size_t i = 0; i < sizeof fixed / sizeof *fixed; i++)
        if (!strcmp(stem, fixed[i])) return 1;
    return n == 4 && (!strncmp(stem, "com", 3) || !strncmp(stem, "lpt", 3)) && stem[3] >= '1' && stem[3] <= '9';
}

/* A store for the mod, its global and profile data read (judged against ver when attached) */
static Store *store_make(const char *id, const uint32_t ver[3], int attached) {
    if (nstores == capstores) {
        const int cap = capstores ? capstores * 2 : 8;
        Store **g = (Store **)realloc(stores, sizeof *g * (size_t)cap);
        if (!g) return NULL;
        stores = g, capstores = cap;
    }
    Store *s = (Store *)calloc(1, sizeof *s);
    if (!s || !(s->id = strdup(id))) {
        free(s);
        return NULL;
    }
    memcpy(s->ver, ver, sizeof s->ver);
    s->attached = attached;
    /* "owner/name" -> "owner~name.json" (ids are lower-case letters, digits, '.', '_' and '-': host/mod_manifest.c; the
       ".json" after the name keeps a name ending in '.' whole on Windows) */
    snprintf(s->file, sizeof s->file, "%s.json", id);
    for (char *c = s->file; *c; c++)
        if (*c == '/' || *c == '\\' || *c == ':') *c = '~';
    if (device_name(s->file)) {   /* ("nul.x~y.json" is NUL on Windows: '_' first, which no id begins with, so no clash) */
        memmove(s->file + 1, s->file, strnlen(s->file, sizeof s->file - 2) + 1);
        s->file[0] = '_';
    }
    s->base_slot = -1;
    for (int i = 0; i < MODSTORE_STAGED_MAX; i++) s->staged[i].slot = -1;
    for (int sc = SC_GLOBAL; sc <= SC_PROFILE; sc++) {
        char path[MODSTORE_PATH];
        int existed;
        if (scope_path(s, sc, 0, path, sizeof path))
            load_file(s, sc, path, &s->sc[sc].d, &s->sc[sc].refused, s->sc[sc].why, sizeof s->sc[sc].why, s->sc[sc].ver,
                      &existed);
    }
    if (cur_slot >= 0) work_from_slot(s, cur_slot);
    stores[nstores++] = s;
    __atomic_store_n(&watching, 1, __ATOMIC_RELAXED);
    return s;
}

void modstore_attach(const char *id, uint32_t major, uint32_t minor, uint32_t patch) {
    const uint32_t ver[3] = {major, minor, patch};
    AcquireSRWLockExclusive(&lock);
    Store *s = store_find(id);
    if (!s) {
        if (!store_make(id, ver, 1)) hos_log_at(MODRT_LOG_WARN, "mod storage: %s: out of memory: its storage is off", id);
    } else if (ver_cmp(s->ver, ver) || !s->attached) {
        /* (started again in this session, perhaps updated: what it wrote stays; the version is the new one's) */
        memcpy(s->ver, ver, sizeof s->ver);
        s->attached = 1;
    }
    ReleaseSRWLockExclusive(&lock);
}

int modstore_watching(void) { return __atomic_load_n(&watching, __ATOMIC_RELAXED); }

int modstore_has(int feature) {
    if (feature <= LSAPI_FEATURE_NONE || feature >= LSAPI_FEATURE_COUNT) return 0;
    const char *name = lsapi_feature_names[feature];
    return !strncmp(name, "storage", 7) && (!name[7] || name[7] == '.');
}

int modstore_slot_of(const char *rel, int file) {
    while (*rel == '/' || *rel == '\\') rel++;
    if (strncmp(rel, "slot_", 5)) return -1;
    const char *p = rel + 5;
    int n = 0, digits = 0;
    for (; *p >= '0' && *p <= '9' && digits < 3; p++, digits++) n = n * 10 + (*p - '0');
    if (!digits || n >= MODSTORE_SLOTS) return -1;
    if (!file) return (!*p || ((*p == '/' || *p == '\\') && !p[1])) ? n : -1;
    if (*p != '/' && *p != '\\') return -1;
    p++;
    static const char want[] = "progress.sav";
    for (size_t i = 0; i < sizeof want; i++) {   /* (with the NUL: the whole rest; any case, as Windows reads it) */
        char c = p[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != want[i]) return -1;
    }
    return n;
}

/* ---- the game's notes ---- */

static SRWLOCK note_lock = SRWLOCK_INIT;
static struct {
    int what, slot;
} notes[MODSTORE_NOTES];
static int nnotes, notes_lost;

void modstore_note(int what, int slot) {
    if (!modstore_watching()) return;
    if (what != MODSTORE_REQUEST && (slot < 0 || slot >= MODSTORE_SLOTS)) return;
    AcquireSRWLockExclusive(&note_lock);
    if (nnotes == MODSTORE_NOTES) {   /* (64 before a frame: never seen; the oldest goes, and the log says so) */
        memmove(notes, notes + 1, sizeof notes[0] * (MODSTORE_NOTES - 1));
        nnotes--;
        notes_lost++;
    }
    notes[nnotes].what = what, notes[nnotes].slot = slot;
    nnotes++;
    ReleaseSRWLockExclusive(&note_lock);
}

/* The mod's storage.save file of slot removed, in order with the writer's other jobs: a save that keeps nothing of this
   playthrough must not leave another playthrough's file there (a new game saved over a slot, or this one saved to another) */
static void delete_scope_file(Store *s, int slot) {
    Job *j = (Job *)calloc(1, sizeof *j);
    if (!j || !scope_path(s, SC_SAVE, slot, j->path, sizeof j->path)) {
        free(j);
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: slot %d's old storage.save could not be handed to the writer to remove",
                   s->id, slot);
        return;
    }
    j->kind = JOB_DELETE_FILE;
    enqueue(j);
    if (s->base_slot == slot) {
        data_free(&s->base);
        s->base_slot = -1, s->base_refused = 0;
    }
}

/* (a staged save's) what was kept for slot: its index in s->staged, or -1 */
static int staged_of(const Store *s, int slot) {
    for (int i = 0; i < MODSTORE_STAGED_MAX; i++)
        if (s->staged[i].slot == slot) return i;
    return -1;
}
static void staged_drop(Store *s, int slot) {
    const int k = staged_of(s, slot);
    if (k >= 0) data_free(&s->staged[k].d), s->staged[k].slot = -1;
}
/* a staged save's close of slot: the request's snapshot (or the data now) kept for its Commit, with whether storage.save was
   refused or touched then: the working data may be another slot's by the Commit */
static void stage(Store *s, int slot) {
    Scope *w = &s->sc[SC_SAVE];
    staged_drop(s, slot);
    int k = staged_of(s, -1);
    if (k < 0) {   /* (more slots closed than kept before a Commit: the first goes) */
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: more than %d slots saved before a Commit: slot %d's data is not kept",
                   s->id, MODSTORE_STAGED_MAX, s->staged[0].slot);
        staged_drop(s, s->staged[0].slot);
        k = 0;
    }
    Data snap;
    if (s->has_pending) {
        snap = s->pending;
        s->has_pending = 0;
        memset(&s->pending, 0, sizeof s->pending);
    } else if (!data_copy(&snap, &w->d)) {
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: out of memory: storage.save is not kept for slot %d", s->id, slot);
        return;
    }
    s->staged[k].slot = slot, s->staged[k].refused = w->refused, s->staged[k].touched = w->touched;
    s->staged[k].d = snap;
}

/* storage.save committed to slot: what a staged save's close kept for it, else the snapshot of the game's save request (or
   the data now, when no request was seen) */
static void commit(Store *s, int slot) {
    Scope *w = &s->sc[SC_SAVE];
    Data snap;
    int refused = w->refused, touched = w->touched;
    const int k = staged_of(s, slot);
    if (k >= 0) {
        snap = s->staged[k].d;
        refused = s->staged[k].refused, touched = s->staged[k].touched;
        s->staged[k].slot = -1;
        memset(&s->staged[k].d, 0, sizeof s->staged[k].d);
    } else if (s->has_pending) {
        snap = s->pending;
        s->has_pending = 0;
        memset(&s->pending, 0, sizeof s->pending);
    } else if (!data_copy(&snap, &w->d)) {
        hos_log_at(MODRT_LOG_WARN, "mod storage: %s: out of memory: storage.save was not committed to slot %d", s->id, slot);
        return;
    }
    if (refused) {   /* (a newer version's data: kept on the disk as it is, in the slot it was read from) */
        data_free(&snap);
        if (!(s->base_refused && s->base_slot == slot)) {
            hos_log_at(MODRT_LOG_WARN, "mod storage: %s: storage.save is a newer version's, read from slot %d: it stays "
                       "there, and slot %d keeps none of this mod's data", s->id, s->base_slot, slot);
            delete_scope_file(s, slot);
        }
        return;
    }
    if (!touched && !(s->base_slot == slot && (s->base.n || s->base.data_version))) {   /* (nothing to keep) */
        data_free(&snap);
        delete_scope_file(s, slot);   /* (no file made, and none left of another playthrough's) */
        return;
    }
    data_free(&s->base);
    s->base_slot = slot, s->base_refused = 0, s->base_why[0] = 0;
    if (!data_copy(&s->base, &snap)) s->base_slot = -1;
    write_scope(s, SC_SAVE, slot, &snap);
}

static void act(int what, int slot) {
    switch (what) {
    case MODSTORE_REQUEST:
        for (int i = 0; i < nstores; i++) {
            Store *s = stores[i];
            if (s->has_pending) data_free(&s->pending);
            s->has_pending = data_copy(&s->pending, &s->sc[SC_SAVE].d);
        }
        break;
    case MODSTORE_READ:
        for (int i = 0; i < nstores; i++) work_from_slot(stores[i], slot);
        cur_slot = slot;
        save_serial++, loaded_pending = 1, loaded_slot = slot;
        break;
    case MODSTORE_WRITTEN:
        for (int i = 0; i < nstores; i++) commit(stores[i], slot);
        cur_slot = slot;
        break;
    case MODSTORE_STAGED:
        for (int i = 0; i < nstores; i++) stage(stores[i], slot);
        break;
    case MODSTORE_UNSTAGED:
        for (int i = 0; i < nstores; i++) staged_drop(stores[i], slot);
        break;
    case MODSTORE_CREATED:
        /* A slot made anew while another one's playthrough is loaded: a new game there (seen without game.state's title
           screen, which empties the data first), whose data starts empty. The game remaking the slot it plays, or a new
           game's first save (no slot loaded), keeps the data */
        if (cur_slot < 0 || cur_slot == slot) break;
        for (int i = 0; i < nstores; i++) work_empty(stores[i]);
        cur_slot = -1;
        save_serial++, loaded_pending = 1, loaded_slot = -1;
        break;
    case MODSTORE_DELETED: {
        Job *j = (Job *)calloc(1, sizeof *j);
        if (j && slot_dir(slot, j->path, sizeof j->path)) {
            j->kind = JOB_DELETE_DIR;
            enqueue(j);
        } else {
            free(j);
        }
        for (int i = 0; i < nstores; i++) staged_drop(stores[i], slot);
        for (int i = 0; i < nstores; i++)
            if (stores[i]->base_slot == slot) {
                data_free(&stores[i]->base);
                stores[i]->base_slot = -1;
            }
        if (cur_slot == slot) cur_slot = -1;
        break;
    }
    default: break;
    }
}

static void act_on_notes(void) {
    struct {
        int what, slot;
    } got[MODSTORE_NOTES];
    AcquireSRWLockExclusive(&note_lock);
    const int n = nnotes, lost = notes_lost;
    memcpy(got, notes, sizeof got[0] * (size_t)n);
    nnotes = 0, notes_lost = 0;
    ReleaseSRWLockExclusive(&note_lock);
    if (lost) hos_log_at(MODRT_LOG_WARN, "mod storage: %d of the game's save notes were lost (more than %d in a frame)", lost,
                         MODSTORE_NOTES);
    for (int i = 0; i < n; i++) act(got[i].what, got[i].slot);
}

/* The global and profile data that changed handed to the writer: all of it (now), or what has been quiet for a second */
static void hand_over(int now) {
    const int64_t t = hos_now_ns();
    for (int i = 0; i < nstores; i++)
        for (int sc = SC_GLOBAL; sc <= SC_PROFILE; sc++) {
            Scope *c = &stores[i]->sc[sc];
            if (!c->dirty || c->refused || (!now && t - c->changed_at < MODSTORE_FLUSH_NS)) continue;
            Data snap;
            if (!data_copy(&snap, &c->d)) continue;   /* (out of memory: tried again at the next frame) */
            c->dirty = 0;
            write_scope(stores[i], sc, 0, &snap);
        }
}

/* The title screen (on builds with game.state): no playthrough. Asked through the first running mod's context, as a script
   would; nothing when no mod runs or the feature is absent */
static void watch_title(void) {
    if (!modrt_nrunning || !lsapi_host_feature(LSAPI_FEATURE_GAME_STATE)) return;
    ModRt *m = modrt_running[0];
    lsapi_game_state st;
    const int title = lsapi_impl_game_state(&m->api, &st) == LSAPI_OK && st.mode == LSAPI_GAME_MODE_TITLE;
    m->message[0] = 0;   /* (what the service said is no call's of the mod's) */
    if (title && !title_was) {
        for (int i = 0; i < nstores; i++) work_empty(stores[i]);
        cur_slot = -1;
        save_serial++, loaded_pending = 1, loaded_slot = -1;
    }
    title_was = title;
    if (title) title_seen = 1;
}

void modstore_frame(void) {
    if (!modstore_watching()) return;
    AcquireSRWLockExclusive(&lock);
    watch_title();   /* (first: a slot read on the title screen in this frame comes after it) */
    act_on_notes();
    hand_over(0);
    ReleaseSRWLockExclusive(&lock);
}

void modstore_fire_loaded(void) {
    if (!modstore_watching()) return;
    AcquireSRWLockExclusive(&lock);
    const int pending = loaded_pending, slot = loaded_slot;
    loaded_pending = 0;
    ReleaseSRWLockExclusive(&lock);
    if (!pending) return;
    const lsapi_save_loaded e = {slot >= 0, slot >= 0 ? slot : 0};
    lsapi_fire_storage_save_loaded(&e);   /* (outside the lock: a listener calls the Store) */
}

void modstore_flush(int64_t timeout_ns) {
    if (!modstore_watching()) return;
    AcquireSRWLockExclusive(&lock);
    act_on_notes();   /* (a save and quit: the game wrote its save after the last frame) */
    hand_over(1);
    ReleaseSRWLockExclusive(&lock);
    const int64_t until = hos_now_ns() + timeout_ns;
    AcquireSRWLockExclusive(&q_lock);
    while ((q_head || q_current) && writer_started) {
        const int64_t left = until - hos_now_ns();
        if (left <= 0) break;
        SleepConditionVariableSRW(&q_done, &q_lock, (DWORD)(left / 1000000 + 1), 0);
    }
    const int waiting = q_head || q_current;
    ReleaseSRWLockExclusive(&q_lock);
    if (waiting) hos_log_at(MODRT_LOG_WARN, "mod storage: the writer had not finished when the game closed: the files it had "
                            "not written keep their last copy");
}

/* ---- the API (longshot_api.h's lsapi_impl_store_*, told which binding; and storage.save.slot): main thread, under the
   lock ---- */

static const char null_json[] = "null";

/* The mod's scope, or an error: NewerDataError (its fields: the scope, the version that wrote it) when its data is refused */
static lsapi_status enter(lsapi_ctx *ctx, int sc, Store **out_s, Scope **out_c) {
    Store *s = store_find(ctx->mod->id);
    if (!s) s = store_make(ctx->mod->id, (const uint32_t[3]){0, 0, 0}, 0);   /* (a run without the loader: tests) */
    if (!s) {
        modrt_message(ctx, "out of memory");
        return LSAPI_E_LIMIT;
    }
    Scope *c = &s->sc[sc];
    if (c->refused) {
        modrt_message(ctx, "%s", c->why);
        modrt_error_fields(ctx, scope_names[sc], c->ver);
        return LSAPI_E_NEWER_DATA;
    }
    *out_s = s, *out_c = c;
    return LSAPI_OK;
}

static lsapi_status check_key(lsapi_ctx *ctx, lsapi_str key) {
    if (key.len >= 1 && key.len <= MODSTORE_KEY_BYTES) return LSAPI_OK;
    modrt_message(ctx, "a key is 1 to %d bytes of text (this one is %zu)", MODSTORE_KEY_BYTES, key.len);
    return LSAPI_E_ARGUMENT;
}

static void changed(Scope *c) {
    c->dirty = 1, c->touched = 1;
    c->changed_at = hos_now_ns();
}

static lsapi_status do_get(lsapi_ctx *ctx, int sc, lsapi_str key, lsapi_json *out) {
    Store *s;
    Scope *c;
    *out = (lsapi_json){null_json, 4};
    AcquireSRWLockExclusive(&lock);
    lsapi_status st = enter(ctx, sc, &s, &c);
    if (st == LSAPI_OK) st = check_key(ctx, key);
    if (st == LSAPI_OK) {
        const int at = data_find(&c->d, key.ptr, key.len);
        /* (copied while the lock is held, into a buffer of the API's thread kept until its next get: the entry itself may
           be taken out of the data once the lock is let go, by the writer's hand-over or a later call) */
        static char *buf;
        static size_t cap;
        if (at >= 0) {
            const size_t n = c->d.v[at]->vlen;
            if (n > cap) {
                char *grown = (char *)realloc(buf, n);
                if (grown) buf = grown, cap = n;
            }
            if (n <= cap) {
                memcpy(buf, EVAL(c->d.v[at]), n);
                *out = (lsapi_json){buf, n};
            } else {
                modrt_message(ctx, "out of memory");
                st = LSAPI_E_LIMIT;
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return st;
}

static lsapi_status do_remove_locked(lsapi_ctx *ctx, int sc, lsapi_str key) {
    Store *s;
    Scope *c;
    lsapi_status st = enter(ctx, sc, &s, &c);
    if (st == LSAPI_OK) st = check_key(ctx, key);
    if (st == LSAPI_OK && data_remove(&c->d, key.ptr, key.len)) changed(c);
    return st;
}

static lsapi_status put_locked(lsapi_ctx *ctx, int sc, Scope *c, lsapi_str key, lsapi_json value);

static lsapi_status do_set(lsapi_ctx *ctx, int sc, lsapi_str key, lsapi_json value) {
    Store *s;
    Scope *c;
    AcquireSRWLockExclusive(&lock);
    lsapi_status st;
    if (value.len == 4 && !memcmp(value.ptr, "null", 4)) {   /* (null is no value: the key goes) */
        st = do_remove_locked(ctx, sc, key);
        ReleaseSRWLockExclusive(&lock);
        return st;
    }
    st = enter(ctx, sc, &s, &c);
    if (st == LSAPI_OK) st = check_key(ctx, key);
    if (st == LSAPI_OK) st = put_locked(ctx, sc, c, key, value);
    ReleaseSRWLockExclusive(&lock);
    return st;
}

/* key's value put into scope c (the lock held), checked against the scope's keys and quota first: nothing changes when it
   is refused. The empty key is the save flags' (FLAGS_KEY): the API checks a mod's keys before this */
static lsapi_status put_locked(lsapi_ctx *ctx, int sc, Scope *c, lsapi_str key, lsapi_json value) {
    lsapi_status st = LSAPI_OK;
    {
        const int at = data_find(&c->d, key.ptr, key.len);
        const size_t before = c->d.bytes, after = before - (at >= 0 ? ESIZE(c->d.v[at]) : 0) + key.len + value.len;
        if (at < 0 && c->d.n >= MODSTORE_KEYS) {
            modrt_message(ctx, "storage.%s holds at most %d keys; nothing was changed", scope_names[sc], MODSTORE_KEYS);
            modrt_error_fields(ctx, scope_names[sc], NULL);
            st = LSAPI_E_QUOTA;
        } else if (after > quotas[sc] && after > before) {
            modrt_message(ctx, "%zu bytes would pass storage.%s's quota of %zu (spec 12.6); nothing was changed", after,
                          scope_names[sc], quotas[sc]);
            modrt_error_fields(ctx, scope_names[sc], NULL);
            st = LSAPI_E_QUOTA;
        } else {
            Ent *e = ent_new(key.ptr, key.len, value.ptr, value.len);
            if (!e || !data_put(&c->d, e)) {
                free(e);
                modrt_message(ctx, "out of memory: nothing was changed");
                st = LSAPI_E_LIMIT;
            } else {
                changed(c);
            }
        }
    }
    return st;
}

static lsapi_status do_has(lsapi_ctx *ctx, int sc, lsapi_str key, bool *out) {
    Store *s;
    Scope *c;
    *out = false;
    AcquireSRWLockExclusive(&lock);
    lsapi_status st = enter(ctx, sc, &s, &c);
    if (st == LSAPI_OK) st = check_key(ctx, key);
    if (st == LSAPI_OK) *out = data_find(&c->d, key.ptr, key.len) >= 0;
    ReleaseSRWLockExclusive(&lock);
    return st;
}

static lsapi_status do_remove(lsapi_ctx *ctx, int sc, lsapi_str key) {
    AcquireSRWLockExclusive(&lock);
    const lsapi_status st = do_remove_locked(ctx, sc, key);
    ReleaseSRWLockExclusive(&lock);
    return st;
}

static lsapi_status do_keys(lsapi_ctx *ctx, int sc, lsapi_str_list *out) {
    Store *s;
    Scope *c;
    out->ptr = NULL, out->len = 0;
    AcquireSRWLockExclusive(&lock);
    lsapi_status st = enter(ctx, sc, &s, &c);
    if (st == LSAPI_OK && c->d.n > s->keys_cap) {
        lsapi_str *g = (lsapi_str *)realloc(s->keys, sizeof *g * (size_t)c->d.n);
        if (!g) {
            modrt_message(ctx, "out of memory");
            st = LSAPI_E_LIMIT;
        } else {
            s->keys = g, s->keys_cap = c->d.n;
        }
    }
    if (st == LSAPI_OK) {
        size_t n = 0;   /* (never the save flags' entry, FLAGS_KEY: no key of the mod's) */
        for (int i = 0; i < c->d.n; i++)
            if (c->d.v[i]->klen) s->keys[n++] = (lsapi_str){EKEY(c->d.v[i]), c->d.v[i]->klen};
        out->ptr = s->keys, out->len = n;
    }
    ReleaseSRWLockExclusive(&lock);
    return st;
}

static lsapi_status do_used(lsapi_ctx *ctx, int sc, int64_t *out) {
    Store *s;
    Scope *c;
    *out = 0;
    AcquireSRWLockExclusive(&lock);
    const lsapi_status st = enter(ctx, sc, &s, &c);
    if (st == LSAPI_OK) *out = (int64_t)c->d.bytes;
    ReleaseSRWLockExclusive(&lock);
    return st;
}

static lsapi_status do_data_version(lsapi_ctx *ctx, int sc, int64_t *out) {
    Store *s;
    Scope *c;
    *out = 0;
    AcquireSRWLockExclusive(&lock);
    const lsapi_status st = enter(ctx, sc, &s, &c);
    if (st == LSAPI_OK) *out = c->d.data_version;
    ReleaseSRWLockExclusive(&lock);
    return st;
}

static lsapi_status do_set_data_version(lsapi_ctx *ctx, int sc, int64_t version) {
    Store *s;
    Scope *c;
    AcquireSRWLockExclusive(&lock);
    lsapi_status st = enter(ctx, sc, &s, &c);
    if (st == LSAPI_OK && (version < 0 || version > MODSTORE_DATA_VERSION_MAX)) {
        modrt_message(ctx, "the version is from 0 to %lld", MODSTORE_DATA_VERSION_MAX);
        st = LSAPI_E_ARGUMENT;
    }
    if (st == LSAPI_OK && c->d.data_version != version) {
        c->d.data_version = version;
        changed(c);
    }
    ReleaseSRWLockExclusive(&lock);
    return st;
}

/* The Store's binding as the scope it is (the generated enum names the bindings in the schema's order: global, profile,
   save); anything else is no scope, which the thunks never pass */
static int scope_of(lsapi_store_binding b) {
    switch (b) {
    case LSAPI_STORE_STORAGE_GLOBAL: return SC_GLOBAL;
    case LSAPI_STORE_STORAGE_PROFILE: return SC_PROFILE;
    case LSAPI_STORE_STORAGE_SAVE: return SC_SAVE;
    default: return -1;
    }
}
#define SCOPE_OR_HOST_ERROR(b)                                                                                             \
    const int sc = scope_of(b);                                                                                            \
    if (sc < 0) return LSAPI_E_HOST

lsapi_status lsapi_impl_store_get(lsapi_ctx *ctx, lsapi_store_binding b, lsapi_str key, lsapi_json *out) {
    SCOPE_OR_HOST_ERROR(b);
    return do_get(ctx, sc, key, out);
}
lsapi_status lsapi_impl_store_has(lsapi_ctx *ctx, lsapi_store_binding b, lsapi_str key, bool *out) {
    SCOPE_OR_HOST_ERROR(b);
    return do_has(ctx, sc, key, out);
}
lsapi_status lsapi_impl_store_set(lsapi_ctx *ctx, lsapi_store_binding b, lsapi_str key, lsapi_json value) {
    SCOPE_OR_HOST_ERROR(b);
    return do_set(ctx, sc, key, value);
}
lsapi_status lsapi_impl_store_remove(lsapi_ctx *ctx, lsapi_store_binding b, lsapi_str key) {
    SCOPE_OR_HOST_ERROR(b);
    return do_remove(ctx, sc, key);
}
lsapi_status lsapi_impl_store_keys(lsapi_ctx *ctx, lsapi_store_binding b, lsapi_str_list *out) {
    SCOPE_OR_HOST_ERROR(b);
    return do_keys(ctx, sc, out);
}
lsapi_status lsapi_impl_store_used_bytes(lsapi_ctx *ctx, lsapi_store_binding b, int64_t *out) {
    SCOPE_OR_HOST_ERROR(b);
    return do_used(ctx, sc, out);
}
lsapi_status lsapi_impl_store_data_version(lsapi_ctx *ctx, lsapi_store_binding b, int64_t *out) {
    SCOPE_OR_HOST_ERROR(b);
    return do_data_version(ctx, sc, out);
}
lsapi_status lsapi_impl_store_set_data_version(lsapi_ctx *ctx, lsapi_store_binding b, int64_t version) {
    SCOPE_OR_HOST_ERROR(b);
    return do_set_data_version(ctx, sc, version);
}

lsapi_status lsapi_impl_storage_save_slot(lsapi_ctx *ctx, bool *present, int64_t *out) {
    (void)ctx;
    AcquireSRWLockExclusive(&lock);
    *present = cur_slot >= 0;
    *out = cur_slot >= 0 ? cur_slot : 0;
    ReleaseSRWLockExclusive(&lock);
    return LSAPI_OK;
}

/* ---- storage.save.flags: the mod's declared save flags (mod.json "saveFlags", spec 9.6) ----

   Kept in the save scope's data as one entry of the empty key (FLAGS_KEY), which no mod's key can be (check_key: 1 to 256
   bytes), its value an object of the flags set so far, by id in byte order: {"metSaria":1,"kills":12}. So they are
   committed, read back, copied, deleted and refused (NewerDataError) with the rest of storage.save, and counted in its
   quota; keys() never lists the entry. A flag never set reads its default; a stored value outside its declared range
   (a later mod version's narrower one) reads the default too. assets/modding/packages/mod-tools/lib/storage.js is the twin. */

#include "mod_json.h"

#define FLAGS_KEY ""

static const ModSaveFlag *flag_decl(lsapi_ctx *ctx, lsapi_str name) {
    const ModManifest *man = modrt_manifest(ctx->mod->id);
    for (int i = 0; man && i < man->nsave_flags; i++)
        if (strlen(man->save_flags[i].id) == name.len && !memcmp(man->save_flags[i].id, name.ptr, name.len))
            return &man->save_flags[i];
    return NULL;
}

static lsapi_status flag_unknown(lsapi_ctx *ctx, lsapi_str name) {
    modrt_message(ctx, "no flag named \"%.*s\" in mod.json's \"saveFlags\"", (int)(name.len > 80 ? 80 : name.len), name.ptr);
    return LSAPI_E_UNKNOWN_NAME;
}

/* The stored flags (the lock held): parsed, NULL when none is stored (or the entry is not an object: then as none) */
static ModJson *flags_parsed(const Scope *c) {
    const int at = data_find(&c->d, FLAGS_KEY, 0);
    if (at < 0) return NULL;
    char why[80];
    ModJson *v = mod_json_parse(EVAL(c->d.v[at]), c->d.v[at]->vlen, why, sizeof why);
    if (v && v->type != MOD_JSON_OBJECT) mod_json_free(v), v = NULL;
    return v;
}

static int64_t flag_value(const ModJson *all, const ModSaveFlag *f) {
    const ModJson *v = all ? mod_json_get(all, f->id) : NULL;
    if (v && v->type == MOD_JSON_NUMBER && v->num >= (double)f->min && v->num <= (double)f->max &&
        v->num == (double)(int64_t)v->num)
        return (int64_t)v->num;
    return f->def;
}

lsapi_status lsapi_impl_storage_save_flags_get(lsapi_ctx *ctx, lsapi_str name, int64_t *out) {
    *out = 0;
    const ModSaveFlag *f = flag_decl(ctx, name);
    Store *s;
    Scope *c;
    AcquireSRWLockExclusive(&lock);
    lsapi_status st = enter(ctx, SC_SAVE, &s, &c);
    if (st == LSAPI_OK && !f) st = flag_unknown(ctx, name);
    if (st == LSAPI_OK) {
        ModJson *all = flags_parsed(c);
        *out = flag_value(all, f);
        mod_json_free(all);
    }
    ReleaseSRWLockExclusive(&lock);
    return st;
}

lsapi_status lsapi_impl_storage_save_flags_has(lsapi_ctx *ctx, lsapi_str name, bool *out) {
    *out = flag_decl(ctx, name) != NULL;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_storage_save_flags_set(lsapi_ctx *ctx, lsapi_str name, int64_t value) {
    const ModSaveFlag *f = flag_decl(ctx, name);
    Store *s;
    Scope *c;
    AcquireSRWLockExclusive(&lock);
    lsapi_status st = enter(ctx, SC_SAVE, &s, &c);
    if (st == LSAPI_OK && !f) st = flag_unknown(ctx, name);
    if (st == LSAPI_OK && (value < f->min || value > f->max)) {
        modrt_message(ctx, "\"%s\" is a %s, from %lld to %lld; %lld is refused and nothing was changed", f->id,
                      f->kind == MOD_FLAG_SWITCH ? "switch" : "counter", (long long)f->min, (long long)f->max,
                      (long long)value);
        st = LSAPI_E_ARGUMENT;
    }
    if (st == LSAPI_OK) {
        /* the stored object again, with this flag's value (ids in byte order, as the fake game's; every id is plain
           letters, digits, . _ -: no escape. A stored member that is no flag's id now is kept, for a later version) */
        ModJson *all = flags_parsed(c);
        const ModJson *m[MOD_SAVE_FLAGS_MAX * 4 + 1];
        int n = 0, placed = 0;
        for (const ModJson *v = all ? all->child : NULL; v && n < MOD_SAVE_FLAGS_MAX * 4; v = v->next)
            if (v->type == MOD_JSON_NUMBER && strcmp(v->key, f->id)) m[n++] = v;
        size_t cap = 2 + (size_t)(n + 1) * (MOD_SAVE_FLAG_ID + 32), len = 0;
        char *text = (char *)malloc(cap);
        if (!text) {
            modrt_message(ctx, "out of memory: nothing was changed");
            st = LSAPI_E_LIMIT;
        } else {
            text[len++] = '{';
            for (int i = 0; i <= n; i++) {
                const char *k;
                long long v;
                if (!placed && (i == n || strcmp(f->id, m[i]->key) < 0)) k = f->id, v = (long long)value, placed = 1, i--;
                else if (i < n) k = m[i]->key, v = (long long)m[i]->num;
                else break;
                if (strlen(k) > MOD_SAVE_FLAG_ID) continue;   /* (no id of this length: a stray member is dropped) */
                len += (size_t)snprintf(text + len, cap - len, "%s\"%s\":%lld", len > 1 ? "," : "", k, v);
            }
            text[len++] = '}';
            st = put_locked(ctx, SC_SAVE, c, (lsapi_str){FLAGS_KEY, 0}, (lsapi_json){text, len});
            free(text);
        }
        mod_json_free(all);
    }
    ReleaseSRWLockExclusive(&lock);
    return st;
}

lsapi_status lsapi_impl_storage_save_flags_names(lsapi_ctx *ctx, lsapi_str_list *out) {
    static lsapi_str names[MOD_SAVE_FLAGS_MAX];   /* (the manifest's ids: kept while the mod runs; main thread) */
    const ModManifest *man = modrt_manifest(ctx->mod->id);
    size_t n = 0;
    for (int i = 0; man && i < man->nsave_flags && n < MOD_SAVE_FLAGS_MAX; i++)
        names[n++] = (lsapi_str){man->save_flags[i].id, strlen(man->save_flags[i].id)};
    out->ptr = names, out->len = n;
    return LSAPI_OK;
}

/* ---- a mod's settings' values (host/modapi/settings.c): a store of their own beside the mod's data ----

   The values of a mod's declared settings (mod.json "settings", spec 11.5) are kept as a second store of the mod's, under
   the id "<owner>/<name>+settings" (a '+' no mod's id has), so in the same three folders, with the same save moments, as
   <owner>~<name>+settings.json: a setting's scope is the folder it is kept in, and the launcher reads and writes the same
   files with the game closed. They never count against the mod's own data, and need no permission. Any thread: the
   Mods tab changes them from the menu's. */

static void settings_name(const char *mod, char *out, size_t cap) { snprintf(out, cap, "%s+settings", mod); }

void modstore_settings_attach(const char *mod, uint32_t major, uint32_t minor, uint32_t patch) {
    char name[200];
    settings_name(mod, name, sizeof name);
    modstore_attach(name, major, minor, patch);
}

/* (under the lock) the settings store of a mod that does not run, for the Mods tab: made with the version of its manifest
   found (what it writes is marked as written by that version, as a run of it would mark it; 0.0.0 when none is found) */
static Store *settings_store_make(const char *mod, const char *name) {
    const ModManifest *man = modrt_manifest(mod);
    const uint32_t ver[3] = {man ? man->version.major : 0, man ? man->version.minor : 0, man ? man->version.patch : 0};
    return store_make(name, ver, 0);
}

int modstore_setting_get(const char *mod, int scope, const char *key, char **json) {
    char name[200];
    settings_name(mod, name, sizeof name);
    *json = NULL;
    if (scope < SC_GLOBAL || scope > SC_SAVE) return 0;
    AcquireSRWLockExclusive(&lock);
    Store *s = store_find(name);
    if (!s) s = settings_store_make(mod, name);   /* (a mod that is not running: the Mods tab's) */
    int r = 0;
    if (s && s->sc[scope].refused) {
        r = -1;
    } else if (s) {
        const int at = data_find(&s->sc[scope].d, key, strlen(key));
        if (at >= 0 && (*json = (char *)malloc(s->sc[scope].d.v[at]->vlen + 1))) {
            memcpy(*json, EVAL(s->sc[scope].d.v[at]), s->sc[scope].d.v[at]->vlen);
            (*json)[s->sc[scope].d.v[at]->vlen] = 0;
            r = 1;
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

int modstore_setting_put(const char *mod, int scope, const char *key, const char *json, int now) {
    char name[200];
    settings_name(mod, name, sizeof name);
    if (scope < SC_GLOBAL || scope > SC_SAVE) return 0;
    AcquireSRWLockExclusive(&lock);
    Store *s = store_find(name);
    if (!s) s = settings_store_make(mod, name);
    int r = 0;
    Scope *c = s ? &s->sc[scope] : NULL;
    if (c && c->refused) {
        r = -1;
    } else if (c && !json) {
        if (data_remove(&c->d, key, strlen(key))) changed(c);
        r = 1;
    } else if (c) {
        Ent *e = ent_new(key, strlen(key), json, strlen(json));
        if (e && c->d.n < MODSTORE_KEYS && data_put(&c->d, e)) {
            changed(c);
            r = 1;
        } else {
            free(e);
        }
    }
    /* (the Mods tab's change: handed to the writer at once, as no frame may come to do it) */
    if (r == 1 && now && scope != SC_SAVE && c->dirty) {
        Data snap;
        if (data_copy(&snap, &c->d)) {
            c->dirty = 0;
            write_scope(s, scope, 0, &snap);
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

/* ---- (longshot) a mod's own data from C: a native mod's storage_get and storage_set (LSN 1.1, host/modapi/native.c), the
   same store and the same rules as its script's do_get and do_set: the key's bytes, the quotas, the key count, a scope a
   newer version wrote refused. The store is the one its start attached (modstore_attach), else made as a test's run makes
   it (enter) ---- */

int modstore_mod_get(const char *mod, int scope, const char *key, char **json) {
    *json = NULL;
    const size_t kl = key ? strlen(key) : 0;
    if (!mod || scope < SC_GLOBAL || scope > SC_SAVE || kl < 1 || kl > MODSTORE_KEY_BYTES) return 0;
    AcquireSRWLockExclusive(&lock);
    Store *s = store_find(mod);
    if (!s) s = store_make(mod, (const uint32_t[3]){0, 0, 0}, 0);
    int r = 0;
    if (s && s->sc[scope].refused) {
        r = -1;
    } else if (s) {
        const Data *d = &s->sc[scope].d;
        const int at = data_find(d, key, kl);
        if (at >= 0 && (*json = (char *)malloc(d->v[at]->vlen + 1))) {
            memcpy(*json, EVAL(d->v[at]), d->v[at]->vlen);
            (*json)[d->v[at]->vlen] = 0;
            r = 1;
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

int modstore_mod_put(const char *mod, int scope, const char *key, const char *json) {
    const size_t kl = key ? strlen(key) : 0;
    if (!mod || scope < SC_GLOBAL || scope > SC_SAVE || kl < 1 || kl > MODSTORE_KEY_BYTES) return 0;
    AcquireSRWLockExclusive(&lock);
    Store *s = store_find(mod);
    if (!s) s = store_make(mod, (const uint32_t[3]){0, 0, 0}, 0);
    Scope *c = s ? &s->sc[scope] : NULL;
    int r = 0;
    if (c && c->refused) {
        r = -1;
    } else if (c && !json) {
        if (data_remove(&c->d, key, kl)) changed(c);
        r = 1;
    } else if (c) {
        const size_t vl = strlen(json);
        const int at = data_find(&c->d, key, kl);
        const size_t before = c->d.bytes, after = before - (at >= 0 ? ESIZE(c->d.v[at]) : 0) + kl + vl;
        if ((at < 0 && c->d.n >= MODSTORE_KEYS) || (after > quotas[scope] && after > before)) {
            hos_log_at(MODRT_LOG_WARN, "mod storage: %s: native code's storage.%s change refused: %s; nothing was changed", mod,
                       scope_names[scope], at < 0 && c->d.n >= MODSTORE_KEYS ? "it holds the most keys a scope may"
                                                                              : "it would pass the scope's quota");
        } else {
            Ent *e = ent_new(key, kl, json, vl);
            if (e && data_put(&c->d, e)) {
                changed(c);
                r = 1;
            } else {
                free(e);
            }
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return r;
}

unsigned modstore_save_serial(void) {
    AcquireSRWLockExclusive(&lock);
    const unsigned n = save_serial;
    ReleaseSRWLockExclusive(&lock);
    return n;
}

int modstore_save_open(void) {
    AcquireSRWLockExclusive(&lock);
    const int open = cur_slot >= 0 || (title_seen && title_was == 0);   /* (a new game: past the title, no slot yet) */
    ReleaseSRWLockExclusive(&lock);
    return open;
}
