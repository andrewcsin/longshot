/* The loader of manifest mods: what it decides, in which order, is host/modapi/modrt.h. host/mods.c calls it while it
   walks the mods folder (modrt_found), after it read mods.json (modrt_listed, modrt_resolve) and at the end of its start
   (modrt_start); the runtimes are made at the first acquire phase after that, on the game's main thread. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "modrt.h"
#include "modrt_internal.h"
#include "game/phases.h"
#include "storage.h"
#include "mod_archive.h"
#include "mod_json.h"
#include "mod_manifest.h"
#include "ui.h"
#include "together.h"
#include "broker_net.h"
#include "../mod_watch.h"   /* (mod_watch_thread: the system mods' TypeScript compiled ahead, prepare_system_code) */

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

/* ---- reading a mod's files: inside its folder only, never through a link ---- */

static int say(char *why, size_t cap, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(why, cap, fmt, a);
    va_end(a);
    return 0;
}

/* a and b the same over n bytes, ASCII case aside */
static int same_ci(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return 1;
}

/* A part of a path inside a mod: what every system can hold as a name, and nothing that leaves the folder or names a
   device (the rules of host/mod_archive.h's names, the ones a relative import can break) */
int modrt_part_ok(const char *p, size_t n) {
    static const char *const devices[] = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"};
    if (!n || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return 0;
    if (p[n - 1] == '.' || p[n - 1] == ' ') return 0;
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)p[i];
        if (c < 0x20 || c == 0x7f || strchr("<>:\"|?*\\", c)) return 0;
    }
    size_t stem = 0;
    while (stem < n && p[stem] != '.') stem++;
    for (size_t d = 0; d < sizeof devices / sizeof *devices; d++) {
        const size_t dn = strlen(devices[d]);
        if (stem != dn) continue;
        size_t i = 0;
        while (i < dn && toupper((unsigned char)p[i]) == devices[d][i]) i++;
        if (i == dn) return 0;
    }
    /* COM0-9 and LPT0-9, and with a superscript 1, 2 or 3 (U+00B9, U+00B2, U+00B3), which Windows takes as devices too */
    if ((same_ci(p, "COM", 3) || same_ci(p, "LPT", 3)) &&
        ((stem == 4 && isdigit((unsigned char)p[3])) ||
         (stem == 5 && (unsigned char)p[3] == 0xC2 && ((unsigned char)p[4] == 0xB9 || (unsigned char)p[4] == 0xB2 ||
                                                     (unsigned char)p[4] == 0xB3))))
        return 0;
    return 1;
}

char *modrt_read_file(const char *root, const char *rel, size_t max, size_t *len, char *why, size_t why_cap) {
    if (!*rel) {
        say(why, why_cap, "no file named");
        return NULL;
    }
    for (const char *p = rel; *p;) {
        const char *e = strchr(p, '/');
        const size_t n = e ? (size_t)(e - p) : strlen(p);
        if (!modrt_part_ok(p, n)) {
            say(why, why_cap, "\"%s\" is not a name a mod's file may have", rel);
            return NULL;
        }
        p += n + (e ? 1 : 0);
        if (e && !*p) {
            say(why, why_cap, "\"%s\" names a folder", rel);
            return NULL;
        }
    }
    char *buf = NULL;
    size_t size = 0;
#ifdef _WIN32
    const size_t rl = strlen(root), fl = strlen(rel);
    char *full = (char *)malloc(rl + fl + 2);
    if (!full) {
        say(why, why_cap, "out of memory");
        return NULL;
    }
    memcpy(full, root, rl);
    size_t at = rl;
    if (at && full[at - 1] != '\\' && full[at - 1] != '/') full[at++] = '\\';
    const size_t base = at;
    for (const char *p = rel; *p; p++) full[at++] = *p == '/' ? '\\' : *p;
    full[at] = 0;
    const int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, full, -1, NULL, 0);
    wchar_t *w = wn > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)wn) : NULL;
    if (!w || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, full, -1, w, wn)) {
        free(full), free(w);
        say(why, why_cap, "%s: the path is not UTF-8 text", rel);
        return NULL;
    }
    /* every folder on the way below root, then the file itself: none may be a link (a reparse point) */
    const int wbase = MultiByteToWideChar(CP_UTF8, 0, full, (int)base, NULL, 0);
    int ok = 1;
    for (int i = wbase; ok && w[i]; i++) {
        if (w[i] != L'\\') continue;
        w[i] = 0;
        const DWORD at_dir = GetFileAttributesW(w);
        if (at_dir == INVALID_FILE_ATTRIBUTES || !(at_dir & FILE_ATTRIBUTE_DIRECTORY) || (at_dir & FILE_ATTRIBUTE_REPARSE_POINT))
            ok = say(why, why_cap, "%s: not found inside the mod's folder (or a link)", rel);
        w[i] = L'\\';
    }
    HANDLE h = ok ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL)
                  : INVALID_HANDLE_VALUE;
    if (ok && h == INVALID_HANDLE_VALUE) ok = say(why, why_cap, "%s: no such file in the mod's folder", rel);
    BY_HANDLE_FILE_INFORMATION info;
    if (ok && (!GetFileInformationByHandle(h, &info) ||
               (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))))
        ok = say(why, why_cap, "%s: not a file (a folder or a link)", rel);
    if (ok) {
        const uint64_t sz = (uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow;
        if (sz > max) ok = say(why, why_cap, "%s is larger than the %zu bytes a mod's file may be here", rel, max);
        else if (!(buf = (char *)malloc((size_t)sz + 1))) ok = say(why, why_cap, "out of memory");
        else {
            DWORD got = 0;
            while (ok && size < sz) {
                const DWORD want = (DWORD)(sz - size > (1u << 30) ? (1u << 30) : sz - size);
                if (!ReadFile(h, buf + size, want, &got, NULL) || !got) ok = say(why, why_cap, "%s cannot be read", rel);
                size += got;
            }
        }
    }
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    free(full), free(w);
    if (!ok) {
        free(buf);
        return NULL;
    }
#else
    int dir = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) {
        say(why, why_cap, "the mod's folder cannot be opened (%s)", strerror(errno));
        return NULL;
    }
    char *path = strdup(rel);
    int fd = -1, ok = path != NULL;
    if (!ok) say(why, why_cap, "out of memory");
    for (char *p = path; ok;) {
        char *slash = strchr(p, '/');
        if (slash) *slash = 0;
        /* (O_NONBLOCK: a FIFO named like a module must not hold the open; it is refused as not a file below) */
        const int next = openat(dir, p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (slash ? O_DIRECTORY : O_NONBLOCK));
        if (next < 0) ok = say(why, why_cap, "%s: %s", rel, errno == ELOOP ? "a link (a mod's files are read from its own "
                                                                              "folder only)" : "no such file in the mod's folder");
        close(dir);
        dir = -1;
        if (!ok) break;
        if (!slash) {
            fd = next;
            break;
        }
        dir = next;
        p = slash + 1;
    }
    if (dir >= 0) close(dir);
    free(path);
    struct stat st;
    if (ok && (fstat(fd, &st) || !S_ISREG(st.st_mode))) ok = say(why, why_cap, "%s: not a file", rel);
    if (ok && (uint64_t)st.st_size > max) ok = say(why, why_cap, "%s is larger than the %zu bytes a mod's file may be here", rel, max);
    if (ok && !(buf = (char *)malloc((size_t)st.st_size + 1))) ok = say(why, why_cap, "out of memory");
    while (ok && size < (size_t)st.st_size) {
        const ssize_t got = read(fd, buf + size, (size_t)st.st_size - size);
        if (got <= 0) ok = say(why, why_cap, "%s cannot be read", rel);
        else size += (size_t)got;
    }
    if (fd >= 0) close(fd);
    if (!ok) {
        free(buf);
        return NULL;
    }
#endif
    buf[size] = 0;
    *len = size;
    return buf;
}

int modrt_file_is(const char *root, const char *rel) {
    char full[1600];
    if (!*rel || (size_t)snprintf(full, sizeof full, "%s/%s", root, rel) >= sizeof full) return 0;
#ifdef _WIN32
    for (char *p = full; *p; p++)
        if (*p == '/') *p = '\\';
    wchar_t w[1600];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, full, -1, w, 1600)) return 0;
    const DWORD at = GetFileAttributesW(w);
    return at != INVALID_FILE_ATTRIBUTES && !(at & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
#else
    struct stat st;
    return !lstat(full, &st) && S_ISREG(st.st_mode);
#endif
}

static int make_dir(const char *path) {
#ifdef _WIN32
    const int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    wchar_t *w = wn > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)wn) : NULL;
    int ok = w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, wn);
    if (ok && !CreateDirectoryW(w, NULL)) {
        const DWORD at = GetFileAttributesW(w);
        ok = at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY) && !(at & FILE_ATTRIBUTE_REPARSE_POINT);
    }
    free(w);
    return ok;
#else
    if (!mkdir(path, 0755)) return 1;
    struct stat st;
    return errno == EEXIST && !lstat(path, &st) && S_ISDIR(st.st_mode);
#endif
}

/* ---- what was found, and the rows of the list ---- */

typedef struct {
    char *id, *path, *rel;
    int package;
    int ok;                 /* the manifest was read */
    int misplaced;          /* it was, but the folder's place does not match its id (folder_matches) */
    ModManifest man;
    char *text;             /* mod.json's bytes, as read (a package's are compared at its unpack) */
    size_t text_len;
    char why[256];          /* why it was not read */
    int system;             /* (longshot) a system mod the build's table trusts (host/modapi/system.c): modrt_found_system */
    int retired;            /* (longshot, hot reload) what was removed from where a copy found later was put back
                               (modrt_returned): never resolved, its id "" so no lookup by id finds it */
} Found;

enum { ROW_OFF, ROW_BROKEN, ROW_NOT_LOADED, ROW_CONTENT, ROW_WAITS, ROW_CANNOT, ROW_PENDING, ROW_RUNNING, ROW_FAILED, ROW_STOPPED,
       ROW_HELD };

typedef struct {
    char *id;
    int enabled, listed;
    char *version;          /* the pin */
    lsapi_perm_bits granted;   /* the permissions mods.json grants it (bits of lsapi_permission) */
    const Found *chosen;    /* the version the resolver chose */
    int reason;             /* (ROW_NOT_LOADED) ModOffReason */
    char other[128];
    int state;              /* ROW_*: written by the main thread, read by the Mods tab's (__atomic) */
    char root[1024];        /* the folder the runtime reads (a package's unpacked folder) */
    lsapi_perm_bits start_grants;
    lsapi_perm_bits missing;   /* (ROW_WAITS) the permissions it waits for */
    int had_granted;        /* mods.json had a "granted" list for it: a prompt for more is an update's */
    char **start_origins;   /* the origins of its granted net:<origin> permissions, normalized (bnet_origin_of) */
    int nstart_origins;
    char why[320];          /* what the state says: written before the state */
    int load_order;         /* its place in the resolver's load order (dependencies first): mods start in it */
    char held[320];         /* (modrt_hold) why it is held back this start, "" not */
    ModRt *rt;
    ModRtStats stats;       /* its runtime's numbers at the last frame's end, for the menu's thread (stats_lock) */
    /* (longshot) the Mods tab's switch while the game runs (Modding API spec 7.6; "Switched while the game runs" below) */
    int live;               /* its switch takes effect at once: a script mod with nothing a start makes (decide_live) */
    int files;              /* host/mods.c serves files of it that the start indexes (modrt_files): never live */
    int start_enabled;      /* its switch at the start (mods.json's): what a row that is not live runs as until a restart */
    int switch_on;          /* the Mods tab's switch now (the menu's thread writes it, the main thread reads it: __atomic) */
    int restart_asked;      /* its page's Start again (the menu's thread: __atomic), done at the next switch frame */
    int turning_off;        /* (main thread) stopped by a switch: its row is off, or not loaded, once it is reaped */
    int gone;               /* (longshot, hot reload) its folder or package was removed while the game runs (modrt_gone) */
    int confine_wait;       /* (longshot) on, and not started live: the game was not confined at its start (live_start_ok) */
    char off_why[320];      /* (turning_off, still switched on) why it does not load now: its row's state once reaped */
    /* (longshot) a system mod (assets/modding/docs/system-mods.md): trusted by the build's table, granted what its manifest lists
       with no prompt, never watched by dev mode; and what inspect() keeps of a runtime that went (its faults and the last) */
    int system, required;
    int kept_faults;
    char kept_fault[200], kept_cost[400];
    ModRtSlow kept_slow;
} Row;

static Found *found;
static int nfound;
static Row *rows;
static int nrows;
static char cache_root[1024];
static int npending, phase_frame, phase_update;
static int want_start;      /* a row became ROW_PENDING since start_pending last found none (main thread) */
static int switch_dirty;    /* a switch or a Start again asked since the last switch frame (__atomic: the menu's thread) */
static char phases_lock;    /* the phases hooked once, from the main thread at the start or the menu's thread later */
static char stats_lock;     /* the rows' stats, written at the frame's end and read by the menu's thread */

static char *dupstr(const char *s) {
    if (!s) return NULL;
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* (longshot) Room for one more found manifest or row. Until modrt_reserve the arrays grow as they need; from then (the end of
   host/mods.c's start: the Mods tab's thread reads the rows, and a row's chosen points into found) they never move, and a
   mod found while the game runs takes one of the LATER places kept, or waits for the next start */
static int frozen, capfound, caprows;
#define LATER 64
static int room(void **p, int *cap, int n, size_t size) {
    if (n < *cap) return 1;
    if (frozen) return 0;
    int c = *cap ? *cap * 2 : 16;
    while (c <= n) c *= 2;
    void *g = realloc(*p, size * (size_t)c);
    if (!g) return 0;
    *p = g, *cap = c;
    return 1;
}
void modrt_reserve(void) {
    if (frozen) return;
    /* (found moved by hand, not realloc'd: the start resolved before this, and each row's chosen points into it. Each is
       moved with it while the old places are still there to count from; a realloc that moved them left every chosen in
       freed memory, read at the first frame's start) */
    Found *g_found = (Found *)malloc(sizeof *found * (size_t)(nfound + LATER));
    if (g_found) {
        if (nfound) memcpy(g_found, found, sizeof *found * (size_t)nfound);
        for (int i = 0; i < nrows; i++)
            if (rows[i].chosen) rows[i].chosen = g_found + (rows[i].chosen - found);
        free(found);
        found = g_found, capfound = nfound + LATER;
    }
    void *g = realloc(rows, sizeof *rows * (size_t)(nrows + LATER));
    if (g) rows = (Row *)g, caprows = nrows + LATER;
    frozen = 1;
}

static Row *row_of(const char *id) {
    for (int i = 0; i < nrows; i++)
        if (!strcmp(rows[i].id, id)) return &rows[i];
    return NULL;
}

static void set_state(Row *r, int state, const char *fmt, ...) {
    if (fmt) {
        va_list a;
        va_start(a, fmt);
        vsnprintf(r->why, sizeof r->why, fmt, a);
        va_end(a);
    } else {
        r->why[0] = 0;
    }
    __atomic_store_n(&r->state, state, __ATOMIC_RELEASE);
}

/* Whether a folder with mod.json sits where its id says (assets/modding/docs/manifest.md, Ids). The launcher installs a mod of the
   portal into mods/<owner>/<name>/, its id owner/name: a folder in a folder of the mods folder is at <owner>/<name> of its
   id (rel ends with "/<id>", or is it: mods/<owner>/<name>/, or deeper as emulators keep folders of folders), so two
   copies cannot claim one id from two unrelated places, and a folder renamed by hand is named, not loaded under an id it
   no longer shows. A folder directly in the mods folder (mods/<name>/: no owner folder) may hold any id: a mod put there
   by hand or being made. Byte for byte: ids are lower case, and so are the folders the launcher makes */
static int folder_matches(const char *rel, const char *id) {
    if (!strchr(rel, '/')) return 1;
    const size_t rl = strlen(rel), il = strlen(id);
    return rl >= il && !memcmp(rel + rl - il, id, il) && (rl == il || rel[rl - il - 1] == '/');
}

/* (longshot) One id, two copies. A mod's grants and its storage are its id's, so a copy that takes an id another copy has
   would take them too, with no prompt. The copy that counts: the folder at its id's place (mods/<owner>/<name>/, where
   the launcher and longshot-mod dev put it: at_home) over every other; with none there, the id's copies must all be in one
   place (one folder, or packages, which are versions for the resolver to pick from), else none of them loads and the row
   says why (copies_clash) */
static int at_home(const Found *f) { return f->ok && !f->package && !f->system && strchr(f->rel, '/') && folder_matches(f->rel, f->id); }
/* 1 when no copy of id counts (why: which, and what to do); 0 when one does, or there is one place */
static int copies_clash(const char *id, char *why, size_t cap) {
    const Found *a = NULL, *b = NULL;
    int homes = 0;
    for (int i = 0; i < nfound; i++) {
        const Found *f = &found[i];
        if (!f->ok || f->system || strcmp(f->id, id)) continue;
        if (at_home(f)) homes++;
        if (!a) a = f;
        else if (!b && (!f->package || !a->package)) b = f;   /* (two packages are one place: versions) */
    }
    if (homes == 1 || !b) return 0;
    if (why && cap)
        snprintf(why, cap, "two copies of %.130s claim its id, mods/%.120s and mods/%.120s, and %s: neither loads (remove one)",
                 id, a->rel, b->rel, homes ? "both are at its place" : "neither is at its place, mods/<owner>/<name>/");
    return 1;
}
/* whether copy f of its id is left out for another (a copy at its id's place wins over every other; of two packages of one
   version, the first) */
static int copy_left_out(int i) {
    const Found *f = &found[i];
    if (copies_clash(f->id, NULL, 0)) return 1;
    int home = 0;
    for (int j = 0; j < nfound && !home; j++) home = j != i && !strcmp(found[j].id, f->id) && at_home(&found[j]);
    if (home) return !at_home(f);
    for (int j = 0; j < i; j++) {
        const Found *g = &found[j];
        if (g->ok && !strcmp(g->id, f->id) && f->package && g->package && !mod_version_cmp(f->man.version, g->man.version))
            return 1;
    }
    return 0;
}

const char *modrt_found(const char *path, const char *rel, int package) {
    Found f;
    memset(&f, 0, sizeof f);
    f.package = package;
    f.path = dupstr(path);
    f.rel = dupstr(rel);
    if (!f.path || !f.rel) goto out_of_memory;
#ifndef _WIN32
    for (char *p = f.path; *p; p++)   /* (host/mods.c joins with '\\' on POSIX too: host/posix translates its own calls) */
        if (*p == '\\') *p = '/';
#endif
    const size_t rl = strlen(rel);
    const int is_zip = package && rl >= 4 && same_ci(rel + rl - 4, ".zip", 4);
    if (package) {
        char why[MOD_ARCHIVE_WHY];
        ModArchive *a = mod_archive_open(f.path, NULL, why, sizeof why);
        if (!a) {
            if (is_zip) {   /* (not the loader's to judge: emulator mods' plain .zip are #134's) */
                free(f.path), free(f.rel);
                return NULL;
            }
            snprintf(f.why, sizeof f.why, "the package cannot be read: %s", why);
        } else if (!mod_archive_has_manifest(a)) {
            mod_archive_close(a);
            if (is_zip) {
                free(f.path), free(f.rel);
                return NULL;
            }
            snprintf(f.why, sizeof f.why, "the package has no mod.json at its root");
        } else {
            void *data = NULL;
            size_t size = 0;
            if (mod_archive_read(a, mod_archive_find(a, "mod.json"), MODRT_MANIFEST_MAX, &data, &size, why, sizeof why))
                f.text = (char *)data, f.text_len = size;
            else snprintf(f.why, sizeof f.why, "its mod.json cannot be read: %s", why);
            mod_archive_close(a);
        }
    } else {
        char why[256];
        f.text = modrt_read_file(f.path, "mod.json", MODRT_MANIFEST_MAX, &f.text_len, why, sizeof why);
        if (!f.text) snprintf(f.why, sizeof f.why, "%s", why);
    }
    if (f.text) {
        char why[256];
        const char *field = "";
        f.ok = mod_manifest_parse(&f.man, f.text, f.text_len, 0, why, sizeof why, &field);
        if (!f.ok) {
            mod_manifest_free(&f.man);
            snprintf(f.why, sizeof f.why, "mod.json%s%s: %s", *field ? ", " : "", field, why);
        } else if (!package && !folder_matches(rel, f.man.id)) {
            snprintf(f.why, sizeof f.why, "its folder mods/%.80s is not where its id %.130s goes: a mod in an owner's folder "
                     "is at mods/<owner>/<name>/ of its id", rel, f.man.id);
            mod_manifest_free(&f.man);
            f.ok = 0, f.misplaced = 1;
        }
    }
    if (f.ok) f.id = dupstr(f.man.id);
    else {
        char id[600];
        snprintf(id, sizeof id, "local/%s", rel);
        f.id = dupstr(id);
        hos_log_at(MODRT_LOG_WARN, "mods: %s: not a mod that can load: %s", rel, f.why);
    }
    if (!f.id) goto out_of_memory;
    if (!room((void **)&found, &capfound, nfound, sizeof *found)) goto out_of_memory;
    found[nfound] = f;
    __atomic_store_n(&nfound, nfound + 1, __ATOMIC_RELEASE);
    return f.id;
out_of_memory:
    if (f.ok) mod_manifest_free(&f.man);
    free(f.path), free(f.rel), free(f.text), free(f.id);
    return NULL;
}

/* (longshot) A system mod's folder, from host/modapi/system.c's scan: refused NULL when the build's table trusts its files */
const char *modrt_found_system(const char *path, const char *name, const char *refused) {
    Found f;
    memset(&f, 0, sizeof f);
    char id[160], rel[200];
    snprintf(id, sizeof id, "system/%s", name);
    snprintf(rel, sizeof rel, "system_mods/%s", name);
    f.path = dupstr(path), f.rel = dupstr(rel), f.id = dupstr(id);
    if (!f.path || !f.rel || !f.id) goto out_of_memory;
#ifndef _WIN32
    for (char *p = f.path; *p; p++)
        if (*p == '\\') *p = '/';
#endif
    if (refused) {
        snprintf(f.why, sizeof f.why, "%s", refused);
    } else {
        char why[256];
        f.text = modrt_read_file(f.path, "mod.json", MODRT_MANIFEST_MAX, &f.text_len, why, sizeof why);
        if (!f.text) {
            snprintf(f.why, sizeof f.why, "%s", why);
        } else {
            const char *field = "";
            /* (MOD_MANIFEST_SYSTEM: the one reading that takes a system/ id; the trust is the table's, checked before) */
            f.ok = mod_manifest_parse(&f.man, f.text, f.text_len, MOD_MANIFEST_SYSTEM, why, sizeof why, &field);
            if (!f.ok) {
                mod_manifest_free(&f.man);
                snprintf(f.why, sizeof f.why, "mod.json%s%s: %s", *field ? ", " : "", field, why);
            } else if (strcmp(f.man.id, id)) {
                snprintf(f.why, sizeof f.why, "its mod.json's id %.80s is not %s", f.man.id, id);
                mod_manifest_free(&f.man);
                f.ok = 0;
            }
        }
    }
    f.system = f.ok;
    if (!f.ok)
        hos_log_at(MODRT_LOG_ERROR, "mods: the built-in mod %s is not loaded: %s", id, f.why);
    if (!room((void **)&found, &capfound, nfound, sizeof *found)) goto out_of_memory;
    found[nfound] = f;
    __atomic_store_n(&nfound, nfound + 1, __ATOMIC_RELEASE);
    return f.id;
out_of_memory:
    if (f.ok) mod_manifest_free(&f.man);
    free(f.path), free(f.rel), free(f.text), free(f.id);
    return NULL;
}

/* (longshot) Whether a permission is of the unsafe tier (modapi/schema/api.toml risk "unsafe": native, memory.read,
   memory.write, hooks.unsafe; and ipc, which only a system mod holds) */
static int unsafe_permission(const char *name) {
    for (int p = 1; p < LSAPI_PERM_COUNT; p++)
        if (!strcmp(name, lsapi_permissions[p].name)) return lsapi_permissions[p].risk == LSAPI_RISK_UNSAFE;
    return 0;
}

/* (longshot) Whether a "granted" JSON array (NULL none) names a permission */
static int granted_names(const char *json, const char *name) {
    char why[64];
    ModJson *g = json ? mod_json_parse(json, strlen(json), why, sizeof why) : NULL;
    int has = 0;
    for (const ModJson *e = g && g->type == MOD_JSON_ARRAY ? g->child : NULL; e && !has; e = e->next)
        has = e->type == MOD_JSON_STRING && !strcmp(e->str, name);
    mod_json_free(g);
    return has;
}

/* (longshot) A trusted system mod's grants: every permission its manifest lists, required and optional, as mods.json's
   "granted" text (no prompt: it ships with Longshot). NULL when the id is no trusted system mod's. system 0 (a tested
   mod's, the game's test mode): the same, but a permission of the unsafe tier only when trusted (the grants mods.c merged
   from the trust file, NULL none) names it: running someone else's tests never gives their mod the player's PC (audit L8) */
static char *manifest_granted(const char *id, int system, const char *trusted) {
    const Found *f = NULL;
    for (int i = 0; i < nfound && !f; i++)
        if ((!system || found[i].system) && !strcmp(found[i].id, id)) f = &found[i];
    if (!f) return NULL;
    size_t cap = 3, k = 0;
    for (int i = 0; i < f->man.npermissions; i++) cap += strlen(f->man.permissions[i]) + 3;
    for (int i = 0; i < f->man.noptional_permissions; i++) cap += strlen(f->man.optional_permissions[i]) + 3;
    char *json = (char *)malloc(cap);
    if (!json) return NULL;
    json[k++] = '[';
    for (int i = 0, n = 0; i < f->man.npermissions + f->man.noptional_permissions; i++) {
        const char *p = i < f->man.npermissions ? f->man.permissions[i] : f->man.optional_permissions[i - f->man.npermissions];
        if (!system && unsafe_permission(p) && !granted_names(trusted, p)) continue;
        k += (size_t)snprintf(json + k, cap - k, "%s\"%s\"", n++ ? "," : "", p);   /* (the reader took them: no quote in one) */
    }
    snprintf(json + k, cap - k, "]");
    return json;
}

int modrt_is_system(const char *id) {
    const Row *r = id ? row_of(id) : NULL;
    if (r) return r->system;
    for (int i = 0; id && i < nfound; i++)   /* (found by the scan, not listed yet: host/mods.c's put_systems asks then) */
        if (found[i].system && !strcmp(found[i].id, id)) return 1;
    return 0;
}

void modrt_listed(const char *id, int enabled, const char *version_json, const char *granted_json) {
    Row *r = row_of(id);
    if (!r) {
        if (!room((void **)&rows, &caprows, nrows, sizeof *rows)) return;
        r = &rows[nrows];
        memset(r, 0, sizeof *r);
        if (!(r->id = dupstr(id))) return;
        __atomic_store_n(&nrows, nrows + 1, __ATOMIC_RELEASE);
    }
    r->listed = 1;
    r->enabled = enabled;
    r->start_enabled = enabled, r->switch_on = enabled;
    /* (longshot) a system mod: granted what its manifest lists, whatever mods.json says, and never pinned to a version */
    char *system_json = manifest_granted(id, 1, NULL);
    r->system = system_json != NULL;
    /* (the game's test mode, host/modapi/testing.c: a mod tested is granted what its manifest lists, as the run asks, but
       of the unsafe tier only what the trust file grants it (granted_json: mods.c merged it in); the list is the run's own,
       never the player's mods.json) */
    if (!r->system && modrt_tests_on()) system_json = manifest_granted(id, 0, granted_json), granted_json = system_json;
    if (r->system) {
        granted_json = system_json, version_json = NULL;
        for (int i = 0; i < nfound; i++)
            if (found[i].system && !strcmp(found[i].id, id) && found[i].text) {
                /* ("system": { "required": true }: the player cannot switch it off. The table has it too: mods.c's add) */
                char why[64];
                ModJson *root = mod_json_parse(found[i].text, found[i].text_len, why, sizeof why);
                const ModJson *sys = root ? mod_json_get(root, "system") : NULL;
                const ModJson *req = sys && sys->type == MOD_JSON_OBJECT ? mod_json_get(sys, "required") : NULL;
                r->required = req && req->type == MOD_JSON_TRUE;
                mod_json_free(root);
            }
    }
    /* (listed again: its grants are mods.json's now, not added to the last) */
    r->granted = 0;
    r->had_granted = granted_json != NULL;
    modrt_perms_listed(id, granted_json);   /* (host/modapi/perms.c: what the page shows and the prompt adds to) */
    char why[128];
    if (version_json) {
        ModJson *v = mod_json_parse(version_json, strlen(version_json), why, sizeof why);
        if (v && v->type == MOD_JSON_STRING) free(r->version), r->version = dupstr(v->str);
        mod_json_free(v);
    }
    if (granted_json) {
        ModJson *g = mod_json_parse(granted_json, strlen(granted_json), why, sizeof why);
        if (g && g->type == MOD_JSON_ARRAY)
            for (const ModJson *e = g->child; e; e = e->next) {
                for (int p = 1; e->type == MOD_JSON_STRING && p < LSAPI_PERM_COUNT; p++)
                    if (!strcmp(e->str, lsapi_permissions[p].name)) r->granted |= LSAPI_PERM_BIT(p);
                /* (an origin's grant, net:wss://...: perms.c keeps it, with those the prompt and the Mods tab give later:
                   modrt_perms_origin) */
            }
        mod_json_free(g);
    }
    free(system_json);
}

void modrt_hold(const char *id, const char *why) {
    Row *r = row_of(id);
    if (!r) {   /* (before its modrt_listed: the row is made here, and listed then) */
        if (!room((void **)&rows, &caprows, nrows, sizeof *rows)) return;
        r = &rows[nrows];
        memset(r, 0, sizeof *r);
        if (!(r->id = dupstr(id))) return;
        __atomic_store_n(&nrows, nrows + 1, __ATOMIC_RELEASE);
    }
    snprintf(r->held, sizeof r->held, "%s", why && *why ? why : "held back");
}

void modrt_refuse(const char *id, const char *why) {
    Row *r = row_of(id);
    if (!r) return;
    snprintf(r->held, sizeof r->held, "%s", why && *why ? why : "refused");
    const int st = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    if (st == ROW_PENDING) npending--;
    if (st == ROW_PENDING || st == ROW_CONTENT || st == ROW_WAITS) set_state(r, ROW_HELD, "%s", r->held);
}

/* ---- deciding ---- */

static const char *off_text(int reason) {
    switch (reason) {
    case MOD_OFF_NOT_INSTALLED: return "it is not installed";
    case MOD_OFF_VERSION_NOT_INSTALLED: return "the version mods.json pins is not installed";
    case MOD_OFF_API: return "it was written for an API version this Longshot does not run";
    case MOD_OFF_LONGSHOT: return "it needs another Longshot release";
    case MOD_OFF_GAME_BUILD: return "it is not for this game's build";
    case MOD_OFF_FEATURE: return "it requires an API feature this game lacks";
    case MOD_OFF_DEPENDENCY_MISSING: return "a mod it needs is not installed";
    case MOD_OFF_DEPENDENCY_DISABLED: return "a mod it needs is off";
    case MOD_OFF_DEPENDENCY_FAILED: return "a mod it needs does not load";
    case MOD_OFF_DEPENDENCY_VERSION: return "a mod it names loads at a version it does not take";
    case MOD_OFF_INCOMPATIBLE: return "it is incompatible with a mod that loads";
    case MOD_OFF_CLAIM: return "another mod that loads claims what it claims";
    case MOD_OFF_CYCLE: return "its dependencies order it after itself";
    }
    return "?";
}

static int permission_of(const char *name) {
    for (int p = 1; p < LSAPI_PERM_COUNT; p++)
        if (!strchr(lsapi_permissions[p].name, '<') && !strcmp(name, lsapi_permissions[p].name)) return p;
    /* net:<origin>: one permission per origin, all of them LSAPI_PERM_NET_ORIGIN (the origins are kept beside the bits) */
    if (!strncmp(name, "net:", 4)) return LSAPI_PERM_NET_ORIGIN;
    return 0;
}

/* Whether the player granted this manifest permission: a bit, or for net:<origin> that very origin, whether mods.json
   listed it or the prompt or the Mods tab granted it since (perms.c keeps both alike; compared as origins:
   "net:wss://x.org:443" granted is "net:wss://x.org" declared, as the engine compares them) */
static int row_granted(const Row *r, lsapi_perm_bits have, const char *name, int p) {
    if (p != LSAPI_PERM_NET_ORIGIN) return (int)(have >> p & 1u);   /* (have: perms.c's, mods.json's and the answers since) */
    return modrt_perms_origin(r->id, name);
}

/* A granted net:<origin>'s origin, normalized, kept for the runtime (an origin no mod can reach, ws: or http:, is not) */
static void keep_origin(Row *r, const char *perm) {
    char origin[300];
    const char *rest = NULL;
    if (!bnet_origin_of(perm + 4, origin, sizeof origin, &rest) || *rest) return;
    for (int i = 0; i < r->nstart_origins; i++)
        if (!strcmp(r->start_origins[i], origin)) return;
    char **grown = (char **)realloc(r->start_origins, sizeof *grown * (size_t)(r->nstart_origins + 1));
    if (!grown) return;
    r->start_origins = grown;
    if ((grown[r->nstart_origins] = dupstr(origin))) r->nstart_origins++;
}

/* The grants a row has now: host/modapi/perms.c's, which hold mods.json's and every answer and switch since (the player's
   prompt, the Mods tab), masked by its manifest: its permissions and optional permissions granted. *lacks: the required
   ones not granted. Its origins for the runtime made again too (r->start_origins): a reload has the origins of now, not
   none (the last start's went to the runtime it gave them) */
static lsapi_perm_bits grants_now(Row *r, lsapi_perm_bits *lacks) {
    const ModManifest *m = &r->chosen->man;
    const lsapi_perm_bits have = modrt_perms_granted(r->id);   /* (perms.c is the source of truth; r->granted is what mods.json said) */
    lsapi_perm_bits grants = 0;
    *lacks = 0;
    for (int i = 0; i < r->nstart_origins; i++) free(r->start_origins[i]);
    free(r->start_origins);
    r->start_origins = NULL, r->nstart_origins = 0;
    for (int i = 0; i < m->npermissions; i++) {
        const int p = permission_of(m->permissions[i]);
        if (p && row_granted(r, have, m->permissions[i], p)) {
            grants |= LSAPI_PERM_BIT(p);
            if (p == LSAPI_PERM_NET_ORIGIN) keep_origin(r, m->permissions[i]);
        } else if (p) {
            *lacks |= LSAPI_PERM_BIT(p);
        }
    }
    for (int i = 0; i < m->noptional_permissions; i++) {
        const int p = permission_of(m->optional_permissions[i]);
        if (p && row_granted(r, have, m->optional_permissions[i], p)) {
            grants |= LSAPI_PERM_BIT(p);
            if (p == LSAPI_PERM_NET_ORIGIN) keep_origin(r, m->optional_permissions[i]);
        }
    }
    return grants;
}

/* Whether a mod with a script can start: its runtime is ours, and every permission it requires is one this Longshot has
   and the player granted (spec 12.4). The grants it gets: those of its permissions and optional permissions granted */
static int can_start(Row *r) {
    const ModManifest *m = &r->chosen->man;
    if (strcmp(m->runtime, "js")) {
        set_state(r, ROW_CANNOT, "its runtime \"%s\" is not one this Longshot runs (\"js\")", m->runtime);
        return 0;
    }
    if ((!m->entry || !*m->entry) && !m->content) {
        set_state(r, ROW_CANNOT, "mod.json names no \"entry\" module");
        return 0;
    }
    /* (longshot) a system-only permission (mods.inspect, mods.control: assets/modding/docs/system-mods.md) in a mod that is not one
       of the build's system mods: refused before anything starts, whatever else its manifest says; never asked for */
    for (int i = 0; !r->system && i < m->npermissions + m->noptional_permissions; i++) {
        const char *name = i < m->npermissions ? m->permissions[i] : m->optional_permissions[i - m->npermissions];
        const int p = permission_of(name);
        if (p && lsapi_permissions[p].system) {
            set_state(r, ROW_CANNOT, "it asks for %s, which only Longshot's built-in mods may hold", name);
            hos_log_at(MODRT_LOG_WARN, "mods: %s asks for %s, a permission only Longshot's built-in mods (system_mods/, "
                       "installed by its build) may hold: it does not start", r->id, name);
            return 0;
        }
    }
    char unknown[160] = "", missing[160] = "", listed[200] = "";
    size_t u = 0, k = 0, l = 0;
    lsapi_perm_bits grants = 0, lacks = 0;
    const lsapi_perm_bits have = modrt_perms_granted(r->id);   /* (perms.c is the source of truth; r->granted is what mods.json said) */
#define ADD(buf, at, ...) (at += (size_t)snprintf(buf + at, at < sizeof buf ? sizeof buf - at : 0, __VA_ARGS__), \
                           at = at < sizeof buf ? at : sizeof buf - 1)
    for (int i = 0; i < m->npermissions; i++) {
        const int p = permission_of(m->permissions[i]);
        if (!p) ADD(unknown, u, "%s%s", u ? ", " : "", m->permissions[i]);
        else if (!row_granted(r, have, m->permissions[i], p))
            ADD(missing, k, "%s%s", k ? ", " : "", m->permissions[i]), lacks |= LSAPI_PERM_BIT(p);
        else grants |= LSAPI_PERM_BIT(p);
        if (p == LSAPI_PERM_NET_ORIGIN && row_granted(r, have, m->permissions[i], p)) keep_origin(r, m->permissions[i]);
        if (p) ADD(listed, l, "%s\"%s\"", l ? ", " : "", m->permissions[i]);
    }
#undef ADD
    for (int i = 0; i < m->noptional_permissions; i++) {
        const int p = permission_of(m->optional_permissions[i]);
        if (p && row_granted(r, have, m->optional_permissions[i], p)) {
            grants |= LSAPI_PERM_BIT(p);
            if (p == LSAPI_PERM_NET_ORIGIN) keep_origin(r, m->optional_permissions[i]);
        }
    }
    if (u) {
        set_state(r, ROW_CANNOT, "it needs permissions this Longshot does not have (API %s): %s", LSAPI_VERSION, unknown);
        return 0;
    }
    if (k) {
        r->missing = lacks;
        set_state(r, ROW_WAITS, "it waits for the player to grant: %s. The game asks; they can be granted in mods.json too, "
                  "in the mod's entry: \"granted\": [%s]", missing, listed);
        return 0;
    }
    r->start_grants = r->system ? grants : grants & ~(lsapi_perm_bits)LSAPI_PERM_SYSTEM_MASK;
    return 1;
}

/* A package's files into <cache>/packages/<sha256>, checked again against the mod.json it was found with */
static int unpack(Row *r, char *why, size_t cap) {
    char dir[1100], hold[MOD_ARCHIVE_WHY];
    const size_t cl = strlen(cache_root);
    const int sep = cl && (cache_root[cl - 1] == '/' || cache_root[cl - 1] == '\\');
    snprintf(dir, sizeof dir, "%.*s", (int)(sep ? cl - 1 : cl), cache_root);
    if (!make_dir(dir)) return say(why, cap, "the cache folder %s cannot be made", dir);
    snprintf(dir + strlen(dir), sizeof dir - strlen(dir), "/packages");
    if (!make_dir(dir)) return say(why, cap, "the cache folder %s cannot be made", dir);
    static int swept;
    if (!swept++) mod_archive_sweep(dir, 600);   /* (what a run that stopped mid-unpack left; not one another run may be making now) */
    ModArchive *a = mod_archive_open(r->chosen->path, NULL, hold, sizeof hold);
    if (!a) return say(why, cap, "the package cannot be read: %s", hold);
    void *data = NULL;
    size_t size = 0;
    int ok = mod_archive_read(a, mod_archive_find(a, "mod.json"), MODRT_MANIFEST_MAX, &data, &size, hold, sizeof hold);
    if (!ok) say(why, cap, "its mod.json cannot be read: %s", hold);
    else if (size != r->chosen->text_len || memcmp(data, r->chosen->text, size))
        ok = say(why, cap, "the package changed while the game started (its mod.json is not the one read before)");
    free(data);
    if (ok && !mod_archive_unpack(a, dir, r->root, sizeof r->root, hold, sizeof hold)) ok = say(why, cap, "it cannot be unpacked: %s", hold);
    mod_archive_close(a);
    return ok;
}

/* A mod the resolver loads, with a script: its grants checked, its package unpacked, and it waits for the next frame to
   start (ROW_PENDING: 1). 0 with its state and the log saying why not; one that waits for permissions has the prompt ask */
static int prepare(Row *r) {
    const ModManifest *m = &r->chosen->man;
    if (!can_start(r)) {
        hos_log_at(MODRT_LOG_WARN, "mods: %s %u.%u.%u: not started: %s", r->id, m->version.major, m->version.minor,
                   m->version.patch, r->why);
        if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == ROW_WAITS) modrt_prompt_start(r->id, r->missing, r->had_granted);
        return 0;
    }
    char why[300];
    int ready = 1;
    if (r->chosen->package) ready = unpack(r, why, sizeof why);
    else if (snprintf(r->root, sizeof r->root, "%s", r->chosen->path) >= (int)sizeof r->root)
        ready = say(why, sizeof why, "its folder's path is too long");
    if (!ready) {
        set_state(r, ROW_CANNOT, "%s", why);
        hos_log_at(MODRT_LOG_WARN, "mods: %s: not started: %s", r->id, why);
        return 0;
    }
    if (!m->entry) {   /* (longshot) a content module and no script: its content is added at the start (content.c), nothing runs */
        set_state(r, ROW_CONTENT, NULL);
        hos_log_at(MODRT_LOG_INFO, "mods: %s %u.%u.%u: loads (its content module only: %s)", r->id, m->version.major,
                   m->version.minor, m->version.patch, m->content);
        return 1;
    }
    set_state(r, ROW_PENDING, NULL);
    npending++;
    want_start = 1;
    hos_log_at(MODRT_LOG_INFO, "mods: %s %u.%u.%u: its script starts at the first frame (%s, in %s)", r->id,
               m->version.major, m->version.minor, m->version.patch, m->entry, r->root);
    return 1;
}

/* The resolver over this list (ModListEntry: mods.json's order, the rows on), with every manifest found (a folder wins over
   packages of its id, spec 5.5; of two of one id and version the first found), this Longshot, its API, the game's build and
   the features this game has: 1, or 0 when out of memory. say: the left-out copies logged (once, at the start) */
static int resolve_with(const ModListEntry *list, int nlist, ModResolveResult *out, int say) {
    memset(out, 0, sizeof *out);
    if (!nlist) return 1;
    const ModManifest **installed = (const ModManifest **)calloc((size_t)nfound + 1, sizeof *installed);
    const char **features = (const char **)calloc(LSAPI_FEATURE_COUNT, sizeof *features);
    if (!installed || !features) {
        free(installed), free(features);
        return 0;
    }
    int ninstalled = 0, nfeatures = 0;
    for (int i = 0; i < nfound; i++) {
        const Found *f = &found[i];
        if (!f->ok || f->retired) continue;
        /* (copies of one id: copy_left_out; so the folder host/mods.c serves files from is the one whose script runs,
           modrt_loads_copy) */
        const int shadowed = copy_left_out(i);
        if (shadowed && say && !copies_clash(f->id, NULL, 0))
            hos_log_at(MODRT_LOG_INFO, "mods: %s: %s is left out (%s)", f->id, f->rel,
                       f->package ? "a package of the same id and version was found first"
                                  : "the copy at its id's place, mods/<owner>/<name>/, counts");
        if (!shadowed) installed[ninstalled++] = &f->man;
    }
    for (int f = 1; f < LSAPI_FEATURE_COUNT; f++)
        if (lsapi_host_feature((lsapi_feature)f)) features[nfeatures++] = lsapi_feature_names[f];
    char build[80];
    size_t bn = 0;
    for (const char *p = hos_main_build_id; *p && bn < sizeof build - 1; p++) build[bn++] = (char)tolower((unsigned char)*p);
    build[bn] = 0;
    ModResolveInput in;
    memset(&in, 0, sizeof in);
    in.installed = installed, in.ninstalled = ninstalled;
    in.list = list, in.nlist = nlist;
    if (!modrt_release(&in.longshot.major, &in.longshot.minor, &in.longshot.patch) && say)
        hos_log_at(MODRT_LOG_INFO, "mods: this Longshot's release (%s) is not a version: a mod that names a longshot version "
                   "it needs does not load", hos_version());
    in.api_major = LSAPI_VERSION_MAJOR, in.api_minor = LSAPI_VERSION_MINOR;
    in.game_build = bn ? build : NULL;
    in.features = features, in.nfeatures = nfeatures;
    const int ok = mod_resolve(&in, out);
    if (!ok) memset(out, 0, sizeof *out);
    free(installed), free(features);
    return ok;
}

static void decide_live(void);

/* (longshot) Whether a player's script may start: only in a confined process (host/sandbox.h), the host's hook says, or
   one whose sandbox was turned off on purpose (HOS_SANDBOX=0: every script mod unconfined); no hook (the tests' builds):
   yes. Asked before every start of a player's script, at the start too, never trusted from what was found: the sandbox
   decides from the mods folder before the loader reads it (a package it did not look into, a mods.json entry it read
   another way), and a script that starts unconfined runs every bug of the interpreter and its bindings as the player.
   A system mod's script is Longshot's own (its files checked against the build's table) and is not asked about. Turned on
   while the game runs in a game started with no script mod on (so not confined): it waits for the next start, which the
   sandbox confines */
static int (*confined_fn)(void);
void modrt_confined_hook(int (*confined)(void)) { confined_fn = confined; }
static int live_start_ok(void) { return !confined_fn || confined_fn(); }
#define CONFINE_WHY "restart the game to start it (it runs confined)"
#define UNCONFINED_WHY "the game is not confined (its sandbox could not confine it, or was not asked to: the log's sandbox " \
                       "lines say which), and a mod's script runs only in a confined game, or with HOS_SANDBOX=0"

void modrt_cache_root(const char *cache_dir) {
    if (!cache_root[0] && cache_dir) snprintf(cache_root, sizeof cache_root, "%s", cache_dir);
}

int modrt_needs_restart(const char *id) {
    const Row *r = id ? row_of(id) : NULL;
    return r && __atomic_load_n(&r->confine_wait, __ATOMIC_ACQUIRE);
}

void modrt_resolve(const char *cache_dir) {
    if (!nfound) return;
    snprintf(cache_root, sizeof cache_root, "%s", cache_dir ? cache_dir : "");
    ModListEntry *list = (ModListEntry *)calloc((size_t)nrows + 1, sizeof *list);
    if (!list) {
        hos_log_at(MODRT_LOG_ERROR, "mods: out of memory: no manifest mod loads");
        return;
    }
    int nlist = 0;
    for (int i = 0; i < nrows; i++) {
        Row *r = &rows[i];
        const Found *any = NULL;
        for (int k = 0; k < nfound && !any; k++)
            if (!strcmp(found[k].id, r->id)) any = &found[k];
        char clash[420];
        if (any && any->ok && copies_clash(r->id, clash, sizeof clash)) {   /* (an id two copies claim: neither, and why) */
            set_state(r, ROW_BROKEN, "%s", clash);
            hos_log_at(MODRT_LOG_WARN, "mods: %s: not loaded: %s", r->id, clash);
            continue;
        }
        if (any && !any->ok) {   /* (its mod.json could not be read: never resolved, whatever the switch) */
            set_state(r, ROW_BROKEN, "%s", any->why);
            continue;
        }
        if (!r->enabled) {
            set_state(r, ROW_OFF, NULL);
            continue;
        }
        if (r->held[0]) {   /* (the unsafe tier: its sites are not the game's build of them; host/mods.c) */
            set_state(r, ROW_HELD, "%s", r->held);
            hos_log_at(MODRT_LOG_WARN, "mods: %s: not loaded: %s", r->id, r->held);
            continue;
        }
        list[nlist++] = (ModListEntry){r->id, 1, r->version};
    }
    ModResolveResult out;
    if (!resolve_with(list, nlist, &out, 1)) {
        hos_log_at(MODRT_LOG_ERROR, "mods: out of memory: no manifest mod loads");
        nlist = 0;
    }
    for (int k = 0; k < out.noff; k++) {
        Row *r = row_of(out.off[k].id);
        if (!r) continue;
        r->reason = out.off[k].reason;
        snprintf(r->other, sizeof r->other, "%s", out.off[k].other ? out.off[k].other : "");
        set_state(r, ROW_NOT_LOADED, "%s (%s%s%s)", off_text(r->reason), mod_off_code(r->reason), r->other[0] ? ": " : "",
                  r->other);
        hos_log_at(MODRT_LOG_WARN, "mods: %s: not loaded: %s", r->id, r->why);
    }
    for (int k = 0; k < out.norder; k++) {
        Row *r = row_of(out.order[k]->id);
        if (!r) continue;
        for (int i = 0; i < nfound && !r->chosen; i++)
            if (&found[i].man == out.order[k]) r->chosen = &found[i];
        const ModManifest *m = out.order[k];
        if (!m->runtime) {
            set_state(r, ROW_CONTENT, NULL);
            hos_log_at(MODRT_LOG_INFO, "mods: %s %u.%u.%u: loads (no script)", r->id, m->version.major, m->version.minor,
                       m->version.patch);
            continue;
        }
        r->load_order = k;   /* (kept for a later start too: a grant answered, a reload) */
        prepare(r);
    }
    mod_resolve_free(&out);
    free(list);
    decide_live();
}

int modrt_broken(const char *id) {
    for (int i = 0; i < nfound; i++)
        if (!strcmp(found[i].id, id)) return !found[i].ok && !found[i].misplaced;   /* (a misplaced one serves nothing) */
    return 0;
}

const ModManifest *modrt_loaded_manifest(const char *id) {
    const Row *r = row_of(id);
    return r && r->chosen && modrt_loads(id) ? &r->chosen->man : NULL;
}

const ModManifest *modrt_system_manifest(const char *id) {
    for (int i = 0; id && i < nfound; i++)
        if (found[i].system && found[i].ok && !strcmp(found[i].id, id)) return &found[i].man;
    return NULL;
}

int modrt_loads(const char *id) {
    const Row *r = row_of(id);
    if (!r || !r->chosen) return 0;
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    return s != ROW_OFF && s != ROW_BROKEN && s != ROW_NOT_LOADED && s != ROW_HELD;
}

int modrt_loads_copy(const char *id, const char *path) {
    if (!modrt_loads(id) || !path) return 0;
    const char *a = row_of(id)->chosen->path, *b = path;
    for (; *a && *b; a++, b++)   /* (host/mods.c joins with '\\'; the loader keeps '/' on POSIX) */
        if (*a != *b && !((*a == '/' || *a == '\\') && (*b == '/' || *b == '\\'))) return 0;
    return !*a && !*b;
}

/* (longshot) The folder a loading mod's own files are read from, for what the host itself takes from a mod (a texture pack's
   images: host/texture_packs.c), when its manifest lists `permission`. A package that runs no script is unpacked now, the first
   time this is asked (as one with a script was by modrt_resolve). A mod with a script must have its grants: one that waits for
   them, or could not start, gives nothing */
int modrt_content_root(const char *id, const char *permission, char *out, size_t cap) {
    Row *r = row_of(id);
    if (!r || !r->chosen || !modrt_loads(id) || !out || !cap) return 0;
    const ModManifest *m = &r->chosen->man;
    int listed = 0;
    for (int i = 0; i < m->npermissions && !listed; i++) listed = !strcmp(m->permissions[i], permission);
    if (!listed) return 0;
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    if (s != ROW_CONTENT && s != ROW_PENDING && s != ROW_RUNNING) return 0;
    if (!r->root[0]) {
        char why[300];
        if (r->chosen->package) {
            if (!unpack(r, why, sizeof why)) {
                r->root[0] = 0;
                hos_log_at(MODRT_LOG_WARN, "mods: %s: its files cannot be used: %s", id, why);
                return 0;
            }
        } else if (snprintf(r->root, sizeof r->root, "%s", r->chosen->path) >= (int)sizeof r->root) {
            r->root[0] = 0;
            return 0;
        }
    }
    return snprintf(out, cap, "%s", r->root) < (int)cap;
}

/* (longshot) A loading mod whose content module may run (host/modapi/content.c): its manifest names one, and the player
   granted it everything it requires (content.add among it), checked as for its script's start. 1 with its folder, its
   manifest and its grants */
int modrt_content_ready(const char *id, char *root, size_t cap, const ModManifest **man, lsapi_perm_bits *grants, int again) {
    Row *r = row_of(id);
    if (!r || !r->chosen || !r->chosen->man.content || !modrt_loads(id)) return 0;
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    /* (again: dev mode's rebuild while the game runs, host/mods.c hos_mods_hot: the mod loads at this start, whatever its
       runtime does now) */
    if ((!again && s != ROW_PENDING && s != ROW_CONTENT) || !r->root[0] || !(r->start_grants >> LSAPI_PERM_CONTENT_ADD & 1u)) return 0;
    *man = &r->chosen->man;
    *grants = r->start_grants;
    return snprintf(root, cap, "%s", r->root) < (int)cap;
}

/* ---- running: the acquire phase ---- */

/* The next mod that waits to start, started: one a frame, in load order, so the game's first frames do not carry every
   mod's entry module at once. 1 when one was looked at */
static int start_pending(void) {
    Row *r = NULL;   /* (the first waiting in load order, not in the rows' order (mods.json's, then as found): a mod's
                        dependencies are running before its entry module imports them) */
    for (int i = 0; i < nrows; i++)
        if (__atomic_load_n(&rows[i].state, __ATOMIC_ACQUIRE) == ROW_PENDING && (!r || rows[i].load_order < r->load_order))
            r = &rows[i];
    if (r) {
        const ModManifest *man = &r->chosen->man;
        char why[320];
        const int64_t t0 = hos_now_ns();
        /* (its grants as they are now, not as they were when it was prepared: a reload, or a start after the player took
           one back or granted one in the Mods tab. One it requires taken back: it waits, and the game asks again) */
        lsapi_perm_bits lacks = 0;
        r->start_grants = grants_now(r, &lacks);
        if (!r->system) r->start_grants &= ~(lsapi_perm_bits)LSAPI_PERM_SYSTEM_MASK;   /* (never a player's mod's, whatever is granted) */
        if (!r->system && !live_start_ok()) {   /* (fail closed: never a player's script in a process that is not confined) */
            set_state(r, ROW_CANNOT, "%s", UNCONFINED_WHY);
            hos_log_at(MODRT_LOG_WARN, "mods: %s: its script is not started: %s", r->id, UNCONFINED_WHY);
            return 1;
        }
        if (r->system && !modrt_system_verify(r->chosen->path, r->id + 7, why, sizeof why)) {
            /* (its files checked again at each start: one changed since the game started is not run as Longshot's own) */
            set_state(r, ROW_FAILED, "%s", why);
            hos_log_at(MODRT_LOG_ERROR, "script runtime: the built-in mod %s did not start: %s", r->id, why);
            return 1;
        }
        if (lacks) {
            r->granted &= ~lacks;
            if (!can_start(r) && __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == ROW_WAITS)
                modrt_prompt_start(r->id, r->missing, 1);
            hos_log_at(MODRT_LOG_WARN, "mods: %s: not started: %s", r->id, r->why);
            return 1;
        }
        /* (its storage first: the entry module may read it at once; host/modapi/storage.c. Only a mod granted storage: a
           store is the files of its three scopes read, and the save moments acted on for it) */
        if (r->start_grants >> LSAPI_PERM_STORAGE & 1u)
            modstore_attach(r->id, man->version.major, man->version.minor, man->version.patch);
        modrt_settings_attach(r->id, man);   /* (its declared settings' values: host/modapi/settings.c, no permission) */
        if (r->system) modrt_settings_migrate(r->id, man);   /* (a setting that was a line of the options file, once) */
        ModRt *m = modrt_create(r->id, r->root, r->start_grants, MODRT_HEAP_LIMIT, why, sizeof why);
        if (m) {   /* (what working with others needs before the entry runs: its imports and its grants; together.h) */
            m->man = man;
            m->system = r->system;
            for (int p = 0; p < man->npermissions; p++)
                if (!strcmp(man->permissions[p], "romfs.read") || !strncmp(man->permissions[p], "memory.read", 11))
                    m->raw_data = 1;
            for (int p = 0; p < man->noptional_permissions; p++)   /* (one it may be granted later counts the same) */
                if (!strcmp(man->optional_permissions[p], "romfs.read") ||
                    !strncmp(man->optional_permissions[p], "memory.read", 11))
                    m->raw_data = 1;
            if (r->nstart_origins) {
                m->origins = r->start_origins, m->norigins = r->nstart_origins;
                r->start_origins = NULL, r->nstart_origins = 0;
            }
        }
        if (m && !modrt_run_entry(m, man->entry, why, sizeof why)) {
            modrt_destroy(m);
            m = NULL;
        }
        if (m && (m->stopped || !modrt_run_add(m))) {
            snprintf(why, sizeof why, "%s", m->stopped ? m->stop_why : "out of memory");
            modrt_destroy(m);
            m = NULL;
        }
        if (!r->chosen->package && !r->system) modrt_watch_script(r->id, r->root, man->entry);   /* (a folder reloads when it changes, even after a
                                                                         reload's entry failed) */
        if (!m) {
            set_state(r, ROW_FAILED, "%s", why);
            hos_log_at(MODRT_LOG_WARN, "script runtime: %s did not start: %s", r->id, why);
            return 1;
        }
        r->rt = m;
        r->kept_faults = 0, r->kept_fault[0] = 0, r->kept_cost[0] = 0, memset(&r->kept_slow, 0, sizeof r->kept_slow);
        modtogether_started(m);   /* (its claims: longshot/mods claimant()) */
        set_state(r, ROW_RUNNING, NULL);
        hos_log_at(MODRT_LOG_INFO, "script runtime: started %s %u.%u.%u (%.1f ms, %zu KB of its %zu MB heap, %d "
                   "subscriptions)", r->id, man->version.major, man->version.minor, man->version.patch,
                   (double)(hos_now_ns() - t0) / 1e6, __atomic_load_n(&m->heap.used, __ATOMIC_RELAXED) >> 10,
                   m->heap.limit >> 20, m->livesubs);
        return 1;
    }
    return 0;
}

static void on_gone(const ModRt *m) {
    modrt_tests_live_gone(m);   /* (a live test run's runner: testing.c) */
    for (int i = 0; i < nrows; i++)
        if (rows[i].rt == m) {
            rows[i].rt = NULL;
            /* (what inspect() shows of it once it went: its faults and the last, with where its time went) */
            rows[i].kept_faults = m->faults_total;
            snprintf(rows[i].kept_fault, sizeof rows[i].kept_fault, "%s", m->last_error);
            snprintf(rows[i].kept_cost, sizeof rows[i].kept_cost, "%s", m->last_cost);
            rows[i].kept_slow = m->slow;
            while (__atomic_test_and_set(&stats_lock, __ATOMIC_ACQUIRE)) {}
            memset(&rows[i].stats, 0, sizeof rows[i].stats);
            __atomic_clear(&stats_lock, __ATOMIC_RELEASE);
            if (rows[i].turning_off) {   /* (switched off in the Mods tab, or a mod it needs was: off, not "stopped") */
                rows[i].turning_off = 0;
                modrt_watch_script(rows[i].id, NULL, NULL);
                /* (on again since, before the reap: off for this frame, and the next switch frame starts it) */
                if (__atomic_load_n(&rows[i].switch_on, __ATOMIC_ACQUIRE) && rows[i].off_why[0])
                    set_state(&rows[i], ROW_NOT_LOADED, "%s", rows[i].off_why);
                else set_state(&rows[i], ROW_OFF, NULL);
                continue;
            }
            if (m->reloading) {   /* (a reload: started again at the next frame, its entry module afresh: host/modapi/watch.c) */
                set_state(&rows[i], ROW_PENDING, NULL);
                want_start = 1;
                continue;
            }
            /* (still watched: its next change, or the inspector's Reload, starts it again: modrt_rows_restart) */
            set_state(&rows[i], ROW_STOPPED, "%s", m->stop_why);
        }
}

/* The rows' stats from their runtimes, for the menu's thread (after modrt_frame_end made them) */
static void publish_stats(void) {
    while (__atomic_test_and_set(&stats_lock, __ATOMIC_ACQUIRE)) {}
    for (int i = 0; i < nrows; i++)
        if (rows[i].rt) rows[i].stats = rows[i].rt->stats;
    __atomic_clear(&stats_lock, __ATOMIC_RELEASE);
}

/* The frame's order, written once here (on_frame, then on_update) and described in assets/modding/docs/api-schema.md's "The
   frame's order"; tests/modrt_test.c's step() and the fake game's frames() follow it. Each service's events keep their
   schema order. */

/* The game frame's payload, the same for frame and update: made at frame, given again at update */
static lsapi_frame frame_payload;

static void on_frame(void *user, uint64_t frame) {
    (void)user;
    static int told;
    static int64_t last;
    if (!game_phase_on_thread(GAME_PHASE_ACQUIRE)) {   /* (the contract says it is: a script never runs elsewhere) */
        if (!told++) hos_log_at(MODRT_LOG_ERROR, "script runtime: the acquire phase ran off the game's main thread: no "
                                "script runs there");
        return;
    }
    modstore_frame();   /* (the game's save moments since the last frame, before any script sees storage.save) */
    modrt_perms_frame();   /* (the player's answers: a mod that waited for a grant may start now, below) */
    if (want_start) want_start = start_pending();
    modrt_tests_frame();   /* (the game's test mode: a mod's test runner started or ended, testing.c; nothing without it) */
    if (!modrt_nrunning) {
        modrt_promises_settle();   /* (the answers of mods that stopped: let go, so a reader waiting on them goes on) */
        return;
    }
    modrt_writes_frame();   /* (Link's life kept to a write of it, before anything reads it: writes.c; one load when none) */
    const int64_t now = hos_now_ns();
    frame_payload = (lsapi_frame){(int64_t)(frame & (uint64_t)LSAPI_INT_MAX), last ? (double)(now - last) / 1e9 : 0.0};
    last = now;
    modrt_frame_begin(frame_payload.frame);
    modui_frame_begin();   /* (the UI's events of the last frame first: the frame's callbacks see their state) */
    modrt_promises_settle();   /* (the API's Promises answered since: permissions.request's; each under its own budget) */
    lsapi_fire_game_frame(&frame_payload);
    modstore_fire_loaded();   /* (storage.save.loaded, order 1: after frame, before update; host/modapi/storage.c) */
    modrt_timers_frame(frame_payload.dt);   /* (time.after, time.every, game.after: after frame, before update) */
}

static void switch_frame(void);

static void on_update(void *user, uint64_t frame) {
    (void)user;
    if (!game_phase_on_thread(GAME_PHASE_ACQUIRE)) return;
    if (!modrt_nrunning) {   /* (the snapshots the renderer gave back after the last mod went: freed, one load when none) */
        modrt_watch_reloads();   /* (a watched mod that failed or stopped, started again at its change: a load when none) */
        switch_frame();   /* (the Mods tab's switches: a mod turned on starts at the next frame; one load when none) */
        modui_frame_end();
        modrt_world_frame_end();   /* (the last mod's world shapes out of the list; one load when none was ever made) */
        modrt_input_settle();   /* (nothing of a mod's input left: the game's own read and mouse; a few loads when none) */
        modrt_actors_frame();   /* (the last mod gone: the actors' site off, and its rules out of the game: a load each) */
        modrt_spawn_frame();    /* (the last mod's spawns still going away: their slots freed; one load when none) */
        modrt_actor_writes_flush();   /* (its writes still pending dropped as they age: nothing when none) */
        modrt_attach_frame();   /* (its attachments being undone, its answers taken back: a few loads when none) */
        modrt_rules_frame();
        modrt_game_events_frame();   /* (and the map, save and flag watches off: host/modapi/game_events.c) */
        return;
    }
    if (frame_payload.frame != (int64_t)(frame & (uint64_t)LSAPI_INT_MAX)) {   /* (frame's ran first this frame) */
        frame_payload = (lsapi_frame){(int64_t)(frame & (uint64_t)LSAPI_INT_MAX), 0.0};
        /* (on_frame did not begin this round: the per-frame caches are keyed on modrt_frame_no, so it moves on here too,
           or a cached state() of an earlier frame would be handed out again) */
        modrt_frame_no = frame_payload.frame;
    }
    lsapi_fire_game_update(&frame_payload);
    modrt_items_frame();    /* (items.checked and items.granted: their order is after update's, items.toml) */
    modrt_actors_frame();   /* (actors.removed, spawned, died, lifted, thrown, dropped and damaged, orders 5 to 11: after the
                               items'; host/modapi/actors.c) */
    modrt_spawn_frame();    /* (actors.spawn's Promises, from what the game made since: after the poll, whose list has the
                               keys; host/modapi/spawn.c) */
    modrt_travel_frame();   /* (world.travel's and player.setAge's Promises: host/modapi/travel.c) */
    modrt_hooks_frame();    /* (what the mods' worker sites recorded since the last frame: host/modapi/hooks.c) */
    modrt_settings_fire();  /* (settings.changed, order 12: host/modapi/settings.c) */
    modrt_perms_fire();     /* (permissions.changed, order 13: host/modapi/perms.c) */
    modrt_input_frame();    /* (the actions' and the pointer's events, orders 14 to 16, then the pad's filters: input.c) */
    modtogether_frame();    /* (calls between mods and their answers, mods' events, registries, the network, workers) */
    modui_update_end();     /* (each mod's UI batch, once, after its update listeners: longshot/ui's requestFlush) */
    modrt_writes_apply();   /* (the frame's writes, after every update listener: host/modapi/writes.c) */
    modrt_actor_writes_flush();   /* (the frame's writes to actors, to the game's table: host/modapi/actors.c) */
    modrt_attach_frame();   /* (the hooks' answers, then the attachments asked and undone: host/modapi/attach.c) */
    modrt_memory_apply();   /* (the frame's memory writes, after the flags': host/modapi/memory.c) */
    modrt_audio_frame();    /* (the placed voices heard from this frame's camera, after every update listener: audio.c) */
    modrt_rules_frame();    /* (the rules added or removed this frame, to the game's table: host/modapi/rules.c) */
    modrt_dev_frame();      /* (dev.reloading, order 17, and the reloads: stopped here, reaped below, started next frame) */
    switch_frame();         /* (lifecycle.stopping, order 18, and the Mods tab's switches: stopped here, reaped below; a mod
                               turned on starts at the next frame) */
    modrt_game_events_frame();   /* (game.mapLoading, mapLoaded, saveWriting, flagChanged, paused, orders 19 to 23: game_events.c) */
    modrt_frame_end();
    publish_stats();
    modrt_reap(on_gone);
    modrt_input_settle();   /* (after the reap: a stopped mod's filters and consumed buttons are no longer the game's read) */
    modui_frame_end();   /* (after the reap: a stopped mod's UI is gone from the snapshot the frame it stops) */
    modrt_world_frame_end();   /* (the world layer's list, after the UI's images settled this frame: host/modapi/gfx_world.c) */
}

/* The runtime's two steps of the acquire phase, added once: at the start when a mod starts or waits, or later when the
   player turns one on in the Mods tab (the menu's thread). 1 when they are there */
static int hook_phases(void) {
    while (__atomic_test_and_set(&phases_lock, __ATOMIC_ACQUIRE)) {}
    if (!phase_frame) {
        /* (orders 100 and 110: the script runtime's, after the engine's own 0 to 99; host/game/phases.h) */
        phase_frame = game_phase_add(GAME_PHASE_ACQUIRE, 100, on_frame, NULL);
        phase_update = phase_frame ? game_phase_add(GAME_PHASE_ACQUIRE, 110, on_update, NULL) : 0;
        if (phase_frame && !phase_update) game_phase_remove(phase_frame), phase_frame = 0;
    }
    const int ok = phase_frame != 0;
    __atomic_clear(&phases_lock, __ATOMIC_RELEASE);
    return ok;
}

/* (longshot) The system mods that start at this start (Discord's at every one), their TypeScript compiled ahead of the
   first frame on a thread of its own, from their files as the build's table verifies them (system.c modrt_system_prepare,
   into ts.c's memory: a trusted module never comes from the disk cache). The frame that starts one then compiles nothing
   on the game's thread: it finds each module by the same key, the source's own bytes, its files verified again there as
   before (start_pending). Nothing waits for the thread: a module not ready by then is compiled at the start, as it was */
#define PREP_MODS 8
static struct { char path[1024], name[160]; } prep_mods[PREP_MODS];
static int nprep_mods;   /* (written before the thread is made, read by it alone after) */
static void prep_main(void *arg) {   /* (quiet: what it could not compile, the start compiles and says why) */
    (void)arg;
    for (int i = 0; i < nprep_mods; i++) modrt_system_prepare(prep_mods[i].path, prep_mods[i].name);
}
static void prepare_system_code(void) {
    static int done;
    if (done || !modrt_ts_version()) return;   /* (once; and only in a game with the compiler) */
    done = 1;
    for (int i = 0; i < nrows && nprep_mods < PREP_MODS; i++) {
        const Row *r = &rows[i];
        if (!r->system || !r->chosen || !r->chosen->path || strncmp(r->id, "system/", 7) ||
            __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != ROW_PENDING)
            continue;
        if (snprintf(prep_mods[nprep_mods].path, sizeof prep_mods[0].path, "%s", r->chosen->path) >= (int)sizeof prep_mods[0].path ||
            snprintf(prep_mods[nprep_mods].name, sizeof prep_mods[0].name, "%s", r->id + 7) >= (int)sizeof prep_mods[0].name)
            continue;
        nprep_mods++;
    }
    /* (oxc's parser, semantic pass, transform and code generator recurse with the source's nesting: the workers' 4 MiB
       (worker.c MODWORKER_STACK), not the watch's 256 KiB; a reserved stack, taken only as deep as it goes) */
    if (nprep_mods && !mod_watch_thread_stack(prep_main, NULL, "lsmod-prep", (size_t)4 << 20))
        hos_log_at(MODRT_LOG_INFO, "script runtime: the system mods' TypeScript is compiled at their start (no thread for "
                   "it ahead)");
}

void modrt_start(void) {
    prepare_system_code();
    int waits = 0;   /* (a mod that waits for the player's grant may start once the prompt is answered) */
    for (int i = 0; i < nrows; i++) waits |= __atomic_load_n(&rows[i].state, __ATOMIC_ACQUIRE) == ROW_WAITS;
    /* (the game's test mode runs at the phases whatever starts: its end, results and exit, are made there) */
    if ((!npending && !waits && !modrt_tests_on()) || phase_frame) return;
    if (hook_phases()) return;
    for (int i = 0; i < nrows; i++)
        if (rows[i].state == ROW_PENDING) set_state(&rows[i], ROW_FAILED, "the frame's phase table is full");
    hos_log_at(MODRT_LOG_ERROR, "script runtime: the acquire phase's table is full: no script mod starts");
}

/* ---- (longshot) switched while the game runs: the Mods tab's switch of a script mod (Modding API spec 7.6) ----

   A row is live when its switch takes effect at once: a mod with a script ("runtime": "js" and an entry) and nothing a
   start makes, so nothing of it outlives its runtime. Not live: a mod whose files host/mods.c serves (a romfs or patches
   folder: the file layers and the size table are made at the start; modrt_files), a texture pack (gfx.textures: the
   renderer's replacements are chosen at the start), one without a script, and a mod that one of those needs (a required
   dependency, through others too): it keeps running as the start made it, so the mod that needs it is never half there.
   Those switch at the next start, as every emulator mod and code mod does (the Mods tab says so).

   The menu's thread writes a live row's switch (modrt_switch) and a Start again (modrt_restart); the main thread applies
   them at the acquire phase after the frame's events (switch_frame, from on_update): the resolver runs again over the
   mods as they run now (every row that is not live as the start made it), and
     - a running mod that is off now, or needs one that is (its dependents, through others too), gets lifecycle.stopping
       (order 18; the mods that need others first, the reverse of the load order), is stopped as a fault stops one
       (everything it made ends at the reap, just after) and its row is off: "turned off" in the log;
     - a mod turned on that the resolver loads beside every mod that runs now starts at the next frame, by the same steps
       as at the start (its grants: the prompt asks for what it lacks; its package unpacked; one entry module a frame in
       load order); one it does not load (a mod it needs is off, a claim or an incompatibility with one that runs) stays
       on in mods.json and its row says why, and it starts by itself once that changes (its dependency turned on);
     - a mod stopped by its faults, or whose entry failed, starts again when its page asks (Start again). */

void modrt_files(const char *id) {
    Row *r = row_of(id);
    if (r) r->files = 1;
}

static int lists_permission(const ModManifest *m, const char *name) {
    for (int i = 0; i < m->npermissions; i++)
        if (!strcmp(m->permissions[i], name)) return 1;
    return 0;
}

static int needs(const ModDep *d) {
    return (d->kind == MOD_DEP_REQUIRED || d->kind == MOD_DEP_UNORDERED) && strcmp(d->id, "longshot");
}

/* (at the end of modrt_resolve) which rows are live: once, from the manifests (each row's version as the start chose it,
   or the first found) */
static void decide_live(void) {
    for (int i = 0; i < nrows; i++) {
        Row *r = &rows[i];
        const ModManifest *m = modrt_manifest(r->id);
        r->live = m && m->runtime && !strcmp(m->runtime, "js") && m->entry && *m->entry && !r->files &&
                  !lists_permission(m, "gfx.textures") && __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != ROW_BROKEN;
    }
    for (int changed = 1; changed;) {   /* (a mod that is not live keeps what it needs as the start made it) */
        changed = 0;
        for (int i = 0; i < nrows; i++) {
            const ModManifest *m = rows[i].live ? NULL : modrt_manifest(rows[i].id);
            for (int d = 0; m && d < m->ndeps; d++) {
                Row *dep = needs(&m->deps[d]) ? row_of(m->deps[d].id) : NULL;
                if (dep && dep->live) dep->live = 0, changed = 1;
            }
        }
    }
}

int modrt_live(const char *id) {
    const Row *r = id ? row_of(id) : NULL;
    return r && r->live;
}

/* (main thread) a row the resolver chose at the start or since, that is not off: what runs, waits or stopped */
static int row_active(const Row *r) {
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    return r->chosen && s != ROW_OFF && s != ROW_BROKEN && s != ROW_NOT_LOADED;
}

static int order_has(const ModResolveResult *o, const char *id) {
    for (int k = 0; k < o->norder; k++)
        if (!strcmp(o->order[k]->id, id)) return 1;
    return 0;
}

static const ModOff *off_of(const ModResolveResult *o, const char *id) {
    for (int k = 0; k < o->noff; k++)
        if (!strcmp(o->off[k].id, id)) return &o->off[k];
    return NULL;
}

/* The resolver over the rows marked in on (mods.json's order) */
static int resolve_rows(const int *on, ModResolveResult *out) {
    ModListEntry *list = (ModListEntry *)calloc((size_t)nrows + 1, sizeof *list);
    if (!list) return 0;
    int n = 0;
    for (int i = 0; i < nrows; i++)
        if (on[i]) list[n++] = (ModListEntry){rows[i].id, 1, rows[i].version};
    const int ok = resolve_with(list, n, out, 0);
    free(list);
    return ok;
}

/* Why a row turned on does not load beside the mods that run: the resolver's reason for it, or the mod that runs which it
   would put out (its claim, its incompatibility) */
static void not_loaded_why(Row *r, const ModResolveResult *o, const int *was, char *why, size_t cap) {
    const ModOff *off = off_of(o, r->id);
    if (off) {
        snprintf(why, cap, "%s (%s%s%s)", off_text(off->reason), mod_off_code(off->reason), off->other ? ": " : "",
                 off->other ? off->other : "");
        r->reason = off->reason;
        return;
    }
    for (int i = 0; i < nrows; i++) {
        const ModOff *lost = was[i] ? off_of(o, rows[i].id) : NULL;
        if (!lost) continue;
        snprintf(why, cap, "it cannot load beside %s, which runs (%s)", rows[i].id, mod_off_code(lost->reason));
        r->reason = lost->reason;
        return;
    }
    snprintf(why, cap, "the resolver does not load it now");
}

/* A running row stopped by the switches: lifecycle.stopping, then stopped (reaped at this frame's end). by: the mod the
   player turned off (its own id, or a dependency's) */
static void stop_running(Row *r, const char *by) {
    ModRt *m = r->rt;
    const int own = !strcmp(by, r->id);
    if (!m->stopped) {
        const lsapi_stopping e = {own ? LSAPI_STOP_REASON_DISABLED : LSAPI_STOP_REASON_DEPENDENCY, {by, strlen(by)}};
        lsapi_fire_lifecycle_stopping(&m->api, &e);   /* (its last callback; a fault in it stops it the same way) */
    }
    modrt_writes_drop(m->id);   /* (what that listener asked to write goes with it, as at a reload) */
    r->turning_off = 1;
    if (m->stopped) return;
    if (r->gone) snprintf(m->stop_why, sizeof m->stop_why, "its files were removed from the mods folder");
    else if (own) snprintf(m->stop_why, sizeof m->stop_why, "turned off in the Mods tab");
    else snprintf(m->stop_why, sizeof m->stop_why, "turned off: %.200s, which it needs, was turned off", by);
    __atomic_store_n(&m->stopped, 1, __ATOMIC_RELEASE);
    hos_log_at(MODRT_LOG_INFO, "script runtime: %s %s", m->id, m->stop_why);
}

/* A row that is not running taken off by the switches: its prompt withdrawn, its start not made */
static void stop_idle(Row *r, int on, const char *why) {
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    if (s == ROW_PENDING && npending > 0) npending--;
    if (s == ROW_WAITS) modrt_perms_withdraw(r->id);
    if (on) set_state(r, ROW_NOT_LOADED, "%s", why);
    else set_state(r, ROW_OFF, NULL);
    hos_log_at(MODRT_LOG_INFO, "mods: %s: %s", r->id, on ? "not loaded now" : "turned off in the Mods tab");
}

static void apply_switches(void) {
    int *keep = (int *)calloc((size_t)nrows + 1, sizeof *keep), *was = (int *)calloc((size_t)nrows + 1, sizeof *was);
    Row **stops = (Row **)calloc((size_t)nrows + 1, sizeof *stops);
    char (*by)[136] = (char (*)[136])calloc((size_t)nrows + 1, sizeof *by);
    if (!keep || !was || !stops || !by) {
        free(keep), free(was), free(stops), free(by);
        hos_log_at(MODRT_LOG_ERROR, "mods: out of memory: the Mods tab's switches wait for the next start");
        return;
    }
    /* 1. what stays: every row that is not live as the start made it, the live ones that are on and loaded */
    for (int i = 0; i < nrows; i++) {
        const Row *r = &rows[i];
        if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == ROW_BROKEN) continue;
        keep[i] = r->live ? __atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE) && row_active(r) : r->start_enabled;
    }
    ModResolveResult out;
    if (!resolve_rows(keep, &out)) goto oom;
    int nstops = 0;
    for (int i = 0; i < nrows; i++) {
        Row *r = &rows[i];
        if (!r->live || !row_active(r) || r->turning_off) continue;
        const int on = __atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE);
        if (on && order_has(&out, r->id)) continue;
        /* (off, or on and a mod it needs is off now: the one the player turned off is named) */
        const ModOff *off = on ? off_of(&out, r->id) : NULL;
        snprintf(by[nstops], sizeof by[nstops], "%s", !on ? r->id : off && off->other ? off->other : "?");
        const Row *d = off && off->other ? row_of(off->other) : NULL;
        for (int hops = 0; d && d->live && __atomic_load_n(&d->switch_on, __ATOMIC_ACQUIRE) && hops < nrows; hops++) {
            /* (a dependency that is itself on but out for its own dependency: the root of the chain is named) */
            const ModOff *up = off_of(&out, d->id);
            if (!up || !up->other) break;
            snprintf(by[nstops], sizeof by[nstops], "%s", up->other);
            d = row_of(up->other);
        }
        if (on) {
            char why[320];
            not_loaded_why(r, &out, keep, why, sizeof why);
            snprintf(r->off_why, sizeof r->off_why, "%s", why);
        } else {
            r->off_why[0] = 0;
        }
        keep[i] = 0;
        stops[nstops++] = r;
    }
    for (int i = 0; i < nrows; i++) was[i] = keep[i] && order_has(&out, rows[i].id);
    mod_resolve_free(&out);
    /* (the mods that need others first: the reverse of the load order, as the player's confirmation named them) */
    for (int a = 0; a < nstops; a++)
        for (int b = a + 1; b < nstops; b++)
            if (stops[b]->load_order > stops[a]->load_order) {
                Row *t = stops[a];
                char tb[136];
                stops[a] = stops[b], stops[b] = t;
                memcpy(tb, by[a], sizeof tb), memcpy(by[a], by[b], sizeof tb), memcpy(by[b], tb, sizeof tb);
            }
    for (int k = 0; k < nstops; k++) {
        Row *r = stops[k];
        const int on = __atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE);
        if (r->rt) stop_running(r, by[k]);
        else stop_idle(r, on, r->off_why);
    }
    /* 2. what starts: each live row turned on that is not loaded, when the resolver loads it beside every mod that stays
       (again until none is added: a mod and the one it needs, turned on in either order) */
    char (*why)[320] = (char (*)[320])calloc((size_t)nrows + 1, sizeof *why);
    if (!why) goto oom;
    for (int added = 1; added;) {
        added = 0;
        for (int i = 0; i < nrows; i++) {
            Row *r = &rows[i];
            if (!r->live || keep[i] || r->turning_off || !__atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE) || row_active(r))
                continue;
            if (!live_start_ok()) {   /* (the game is not confined: the script waits for a start that confines it) */
                if (!r->confine_wait) {
                    __atomic_store_n(&r->confine_wait, 1, __ATOMIC_RELEASE);
                    set_state(r, ROW_CANNOT, CONFINE_WHY);
                    hos_log_at(MODRT_LOG_WARN, "mods: %s: turned on while the game runs, not started: the game was not confined "
                               "at its start (no script mod was on), so it starts at the next start, confined", r->id);
                }
                continue;
            }
            keep[i] = 1;
            if (!resolve_rows(keep, &out)) {
                free(why);
                goto oom;
            }
            int fits = order_has(&out, r->id);
            for (int j = 0; j < nrows && fits; j++) fits = !was[j] || order_has(&out, rows[j].id);
            if (!fits) {
                not_loaded_why(r, &out, was, why[i], sizeof why[i]);
                keep[i] = 0;
                mod_resolve_free(&out);
                continue;
            }
            for (int k = 0; k < out.norder; k++) {   /* (its version as the resolver chose it; the load order of every row) */
                Row *o = row_of(out.order[k]->id);
                if (!o) continue;
                o->load_order = k;
                if (o == r && !r->chosen)
                    for (int f = 0; f < nfound; f++)
                        if (&found[f].man == out.order[k]) __atomic_store_n(&r->chosen, &found[f], __ATOMIC_RELEASE);
            }
            mod_resolve_free(&out);
            was[i] = 1, added = 1;
            why[i][0] = 0;
            if (r->chosen) {
                hos_log_at(MODRT_LOG_INFO, "mods: %s: turned on in the Mods tab", r->id);
                prepare(r);   /* (ROW_PENDING: it starts at the next frame; or it waits for the prompt's answer) */
            }
        }
    }
    for (int i = 0; i < nrows; i++) {
        Row *r = &rows[i];
        if (!r->live || r->turning_off || row_active(r)) continue;
        const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
        if (!__atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&r->confine_wait, 0, __ATOMIC_RELEASE);
            if (s != ROW_OFF) set_state(r, ROW_OFF, NULL);
        } else if (why[i][0] && (s != ROW_NOT_LOADED || strcmp(r->why, why[i]))) {
            set_state(r, ROW_NOT_LOADED, "%s", why[i]);
            hos_log_at(MODRT_LOG_WARN, "mods: %s: turned on, not loaded: %s", r->id, why[i]);
        }
    }
    free(why);
    free(keep), free(was), free(stops), free(by);
    return;
oom:
    free(keep), free(was), free(stops), free(by);
    hos_log_at(MODRT_LOG_ERROR, "mods: out of memory: the Mods tab's switches wait for the next start");
}

/* (main thread, from on_update) what the menu's thread asked since the last frame */
static void switch_frame(void) {
    if (!__atomic_load_n(&switch_dirty, __ATOMIC_RELAXED) || !__atomic_exchange_n(&switch_dirty, 0, __ATOMIC_ACQ_REL)) return;
    for (int i = 0; i < nrows; i++) {
        Row *r = &rows[i];
        if (!__atomic_exchange_n(&r->restart_asked, 0, __ATOMIC_ACQ_REL)) continue;
        if (r->live && !__atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE)) continue;   /* (turned off since: it stays off) */
        if (modrt_rows_restart(r->id))
            hos_log_at(MODRT_LOG_INFO, "script runtime: %s: starting again (its page in the Mods tab)", r->id);
    }
    apply_switches();
}

void modrt_switch(const char *id, int on) {
    Row *r = id ? row_of(id) : NULL;
    if (!r || !r->live) return;
    __atomic_store_n(&r->switch_on, on != 0, __ATOMIC_RELEASE);
    __atomic_store_n(&switch_dirty, 1, __ATOMIC_RELEASE);
    if (on && !hook_phases())
        hos_log_at(MODRT_LOG_ERROR, "script runtime: the acquire phase's table is full: %s starts at the next start", id);
}

int modrt_restart(const char *id) {
    Row *r = id ? row_of(id) : NULL;
    if (!r || !r->chosen) return 0;
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    if (s != ROW_FAILED && s != ROW_STOPPED) return 0;
    __atomic_store_n(&r->restart_asked, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&switch_dirty, 1, __ATOMIC_RELEASE);
    return hook_phases();
}

/* ---- (longshot) what host/mods.c's rescan found while the game runs (hot reload, host/modapi/watch.c), main thread ---- */

int modrt_added(const char *id) {
    Row *r = id ? row_of(id) : NULL;
    if (!r) return -1;
    const Found *any = NULL;
    for (int k = 0; k < nfound && !any; k++)
        if (!strcmp(found[k].id, id)) any = &found[k];
    if (!any || !any->ok) {
        set_state(r, ROW_BROKEN, "%s", any ? any->why : "it was not found");
        return -1;
    }
    const ModManifest *m = &any->man;
    r->live = m->runtime && !strcmp(m->runtime, "js") && m->entry && *m->entry && !r->files &&
              !lists_permission(m, "gfx.textures");
    r->start_enabled = 0;   /* (not at the start: what a start makes of it waits for the next) */
    set_state(r, ROW_OFF, NULL);
    if (!r->enabled) return 0;
    if (r->live && !live_start_ok()) {   /* (the game is not confined: its script waits for a start that confines it) */
        __atomic_store_n(&r->switch_on, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&r->confine_wait, 1, __ATOMIC_RELEASE);
        set_state(r, ROW_CANNOT, CONFINE_WHY);
        hos_log_at(MODRT_LOG_WARN, "mods: %s: added while the game runs, not started: the game was not confined at its start "
                   "(no script mod was on), so it starts at the next start, confined", id);
        return 0;
    }
    if (r->live) {   /* (as the Mods tab's switch on: the resolver beside what runs, then its start; the prompt if it lacks) */
        __atomic_store_n(&r->switch_on, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&switch_dirty, 1, __ATOMIC_RELEASE);
        return hook_phases() ? 2 : 0;
    }
    if (m->runtime || m->content || lists_permission(m, "gfx.textures")) return 0;
    /* (files only: loaded now when the resolver loads it beside every mod that is loaded) */
    int *keep = (int *)calloc((size_t)nrows + 1, sizeof *keep);
    if (!keep) return 0;
    for (int i = 0; i < nrows; i++) keep[i] = &rows[i] == r || row_active(&rows[i]);
    ModResolveResult out;
    int loads = 0;
    if (resolve_rows(keep, &out)) {
        loads = order_has(&out, id);
        for (int i = 0; i < nrows && loads; i++) loads = &rows[i] == r || !keep[i] || order_has(&out, rows[i].id);
        for (int k = 0; loads && k < out.norder; k++)
            if (out.order[k] == m || !strcmp(out.order[k]->id, id))
                for (int f = 0; f < nfound; f++)
                    if (&found[f].man == out.order[k]) __atomic_store_n(&r->chosen, &found[f], __ATOMIC_RELEASE);
        if (!loads) {
            char why[320];
            not_loaded_why(r, &out, keep, why, sizeof why);
            set_state(r, ROW_NOT_LOADED, "%s", why);
        }
        mod_resolve_free(&out);
    }
    free(keep);
    if (!loads || !r->chosen) return 0;
    r->start_enabled = 1;
    set_state(r, ROW_CONTENT, NULL);
    hos_log_at(MODRT_LOG_INFO, "mods: %s: added while the game runs: loads (no script)", id);
    return 1;
}

void modrt_gone(const char *id) {
    Row *r = id ? row_of(id) : NULL;
    if (!r || r->gone) return;
    r->gone = 1;
    if (r->live) {   /* (as a switch off: lifecycle.stopping, the mods that need it first) */
        __atomic_store_n(&r->switch_on, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&switch_dirty, 1, __ATOMIC_RELEASE);
        return;
    }
    if (r->rt) stop_running(r, r->id);
    else if (row_active(r)) stop_idle(r, 0, "");
    modrt_watch_script(id, NULL, NULL);
}

/* (the folder of a mod or package, as host/mods.c and the found copies name it: '\\' and '/' alike) */
static int same_place(const char *a, const char *b) {
    for (;; a++, b++) {
        const char x = *a == '\\' ? '/' : *a, y = *b == '\\' ? '/' : *b;
#ifdef _WIN32
        if (tolower((unsigned char)x) != tolower((unsigned char)y)) return 0;
#else
        if (x != y) return 0;
#endif
        if (!x) return 1;
    }
}

int modrt_can_return(const char *id) {
    const Row *r = id ? row_of(id) : NULL;
    return r && r->gone && !r->rt && !r->turning_off && !row_active(r);
}

int modrt_returned(const char *id) {
    Row *r = id ? row_of(id) : NULL;
    if (!modrt_can_return(id)) return 0;
    int last = -1;   /* (the copy found now: the newest of id) */
    for (int k = 0; k < nfound; k++)
        if (!strcmp(found[k].id, id)) last = k;
    if (last < 0) return 0;
    static char gone_id[] = "";
    for (int k = 0; k < last; k++)   /* (what was there before, at that place: what was removed, never read again) */
        if (!strcmp(found[k].id, id) && same_place(found[k].path, found[last].path)) {
            found[k].retired = 1;
            __atomic_store_n(&found[k].id, gone_id, __ATOMIC_RELEASE);   /* (its own string stays: host/mods.c may hold it) */
        }
    r->gone = 0, r->files = 0, r->live = 0, r->off_why[0] = 0;
    __atomic_store_n(&r->confine_wait, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&r->chosen, NULL, __ATOMIC_RELEASE);   /* (modrt_added, or the start it waits for, chooses again) */
    hos_log_at(MODRT_LOG_INFO, "mods: %s: put back in the mods folder while the game runs: looked at again", id);
    return 1;
}

int modrt_package_changed(const char *id) {
    Row *r = id ? row_of(id) : NULL;
    if (!r || !r->chosen || !r->chosen->package || !r->live || r->gone) return 0;
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    if (s != ROW_RUNNING && s != ROW_PENDING && s != ROW_FAILED && s != ROW_STOPPED) return s == ROW_OFF;   /* (off: its next
                                                                                     start unpacks it as it is then) */
    char why[300];
    if (!unpack(r, why, sizeof why)) {   /* (its mod.json changed too: a restart reads it) */
        hos_log_at(MODRT_LOG_INFO, "mods: %s: its package changed: %s; it applies at the next start", id, why);
        return 0;
    }
    hos_log_at(MODRT_LOG_INFO, "mods: %s: its package changed: unpacked again into %s, reloaded at the next frame", id, r->root);
    modrt_watch_request(id);
    return 1;
}

int modrt_dependents(const char *id, char *out, size_t cap) {
    if (cap) out[0] = 0;
    const Row *self = id ? row_of(id) : NULL;
    if (!self || !self->live || !nrows) return 0;
    char *mark = (char *)calloc((size_t)nrows, 1);
    if (!mark) return 0;
    mark[self - rows] = 1;
    for (int changed = 1; changed;) {   /* (the running mods that need it, through others too) */
        changed = 0;
        for (int i = 0; i < nrows; i++) {
            const Found *f = __atomic_load_n(&rows[i].chosen, __ATOMIC_ACQUIRE);
            const int s = __atomic_load_n(&rows[i].state, __ATOMIC_ACQUIRE);
            if (mark[i] || !f || !rows[i].live || (s != ROW_RUNNING && s != ROW_PENDING && s != ROW_WAITS)) continue;
            for (int d = 0; d < f->man.ndeps && !mark[i]; d++) {
                const Row *dep = needs(&f->man.deps[d]) ? row_of(f->man.deps[d].id) : NULL;
                if (dep && mark[dep - rows]) mark[i] = 1, changed = 1;
            }
        }
    }
    int n = 0;
    size_t k = 0;
    for (int i = 0; i < nrows; i++) {
        if (!mark[i] || &rows[i] == self) continue;
        const ModManifest *m = modrt_manifest(rows[i].id);
        const char *name = m && m->name ? m->name : rows[i].id;
        if (cap && k < cap) k += (size_t)snprintf(out + k, cap - k, "%s%s", n ? ", " : "", name);
        if (k >= cap && cap) k = cap - 1;
        n++;
    }
    free(mark);
    return n;
}

/* ---- what the run time asks of the manifests: claims and keybind settings ---- */

const char *modrt_claim_declarer(const char *claim, const char *except_id) {
    for (int i = 0; i < nrows; i++) {
        const Row *r = &rows[i];
        const int st = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
        if (!r->chosen || (st != ROW_RUNNING && st != ROW_PENDING) || (except_id && !strcmp(r->id, except_id))) continue;
        for (int k = 0; k < r->chosen->man.nclaims; k++)
            if (!strcmp(r->chosen->man.claims[k], claim)) return r->id;
    }
    return NULL;
}

int modrt_keybind_setting(const char *id, const char *setting, char *key, size_t key_cap, char *pad, size_t pad_cap) {
    if (key_cap) key[0] = 0;
    if (pad_cap) pad[0] = 0;
    /* (its key, and a button the player chose, are the setting's value: settings.c; the controller chord the manifest
       gives the action, "pad" beside the setting, when the value has no button) */
    char vkey[64] = "", vpad[64] = "";
    const int have = modrt_setting_keybind(id, setting, vkey, sizeof vkey, vpad, sizeof vpad);
    if (have < 0) return -1;
    const Row *r = id ? row_of(id) : NULL;
    if (!r || !r->chosen || !r->chosen->text) return 0;
    char why[128];
    ModJson *root = mod_json_parse(r->chosen->text, r->chosen->text_len, why, sizeof why);
    const ModJson *list = root ? mod_json_get(root, "settings") : NULL;
    int found = 0;
    for (const ModJson *x = list && list->type == MOD_JSON_ARRAY ? list->child : NULL; x && !found; x = x->next) {
        const ModJson *sid = x->type == MOD_JSON_OBJECT ? mod_json_get(x, "id") : NULL;
        if (!sid || sid->type != MOD_JSON_STRING || strcmp(sid->str, setting)) continue;
        const ModJson *type = mod_json_get(x, "type"), *def = mod_json_get(x, "default"), *p = mod_json_get(x, "pad");
        if (!type || type->type != MOD_JSON_STRING || strcmp(type->str, "keybind")) {
            found = -1;
            break;
        }
        found = 1;
        if (def && def->type == MOD_JSON_STRING) snprintf(key, key_cap, "%s", def->str);
        if (p && p->type == MOD_JSON_STRING) snprintf(pad, pad_cap, "%s", p->str);
    }
    mod_json_free(root);
    if (have == 1) {
        snprintf(key, key_cap, "%s", vkey);
        if (vpad[0]) snprintf(pad, pad_cap, "%s", vpad);
        found = 1;
    }
    return found;
}

/* ---- the Mods tab ---- */

void modrt_tab(const char *id, char *detail, size_t detail_cap, char *note, size_t note_cap) {
    const Row *r = row_of(id);
    const Found *f = r && r->chosen ? r->chosen : NULL;
    for (int i = 0; i < nfound && !f; i++)
        if (!strcmp(found[i].id, id)) f = &found[i];
    if (detail_cap) detail[0] = 0;
    if (note_cap) note[0] = 0;
    if (!f) return;
    size_t k = 0;
#define ADD(buf, cap, ...) (k += (size_t)snprintf(buf + k, k < cap ? cap - k : 0, __VA_ARGS__), k = k < cap ? k : cap - 1)
    if (!f->ok) {
        if (f->misplaced) ADD(detail, detail_cap, "A folder: not where its id goes.");
        else ADD(detail, detail_cap, "%s: mod.json cannot be read.", f->package ? "A package" : "A folder");
    } else {
        const ModManifest *m = &f->man;
        /* (the unsafe tier, in the same words everywhere: spec 12.4. A permission of risk "unsafe" in its manifest, or its own
           sites: memory.*, hooks.unsafe) */
        int unsafe = 0;
        for (int i = 0; i < m->npermissions + m->noptional_permissions && !unsafe; i++) {
            const int p = permission_of(i < m->npermissions ? m->permissions[i] : m->optional_permissions[i - m->npermissions]);
            unsafe = p && lsapi_permissions[p].risk == LSAPI_RISK_UNSAFE;
        }
        if (unsafe) ADD(detail, detail_cap, "Unsafe: full access to the running game, only for mods you trust. ");
        ADD(detail, detail_cap, "%s %u.%u.%u%s. ", m->name ? m->name : m->id, m->version.major, m->version.minor,
            m->version.patch, f->package ? " (package)" : "");
        if (m->runtime) ADD(detail, detail_cap, "Script: %s. ", m->entry ? m->entry : "?");
        else ADD(detail, detail_cap, "No script. ");
        if (m->npermissions) {
            ADD(detail, detail_cap, "Permissions:");
            for (int i = 0; i < m->npermissions; i++) ADD(detail, detail_cap, "%s %s", i ? "," : "", m->permissions[i]);
            ADD(detail, detail_cap, ".");
        }
        if (k && detail[k - 1] == ' ') detail[--k] = 0;
    }
    k = 0;
    const int s = r ? __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) : ROW_OFF;
    switch (s) {
    case ROW_BROKEN: ADD(note, note_cap, "Not loaded: %s.", r->why); break;
    case ROW_NOT_LOADED: ADD(note, note_cap, "Not loaded: %s.", r->why); break;
    case ROW_HELD: ADD(note, note_cap, "Not loaded: %s.", r->why); break;
    case ROW_WAITS: ADD(note, note_cap, "Not started: %s.", r->why); break;
    case ROW_CANNOT: ADD(note, note_cap, "Not started: %s.", r->why); break;
    case ROW_PENDING: ADD(note, note_cap, "Starts at the first frame."); break;
    case ROW_OFF:   /* (a live mod turned on: the next frame takes it) */
        if (r && r->live && __atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE)) ADD(note, note_cap, "Starts at the next frame.");
        break;
    case ROW_RUNNING: {
        char claims[400];
        modrt_claims_note(r->id, claims, sizeof claims);   /* (what it holds of camera and input.pad: claims.c) */
        ADD(note, note_cap, "Running.%s%s", claims[0] ? " " : "", claims);
        break;
    }
    case ROW_FAILED: ADD(note, note_cap, "Did not start: %s.", r->why); break;
    case ROW_STOPPED: ADD(note, note_cap, "Stopped for this session: %s.", r->why); break;
    default: break;
    }
#undef ADD
}

/* ---- what the services and the menu read of the rows ---- */

const ModManifest *modrt_manifest(const char *id) {
    const Row *r = row_of(id);
    if (r && r->chosen) return &r->chosen->man;
    for (int i = 0; i < nfound; i++)   /* (not loaded: the first one found, as the Mods tab names it) */
        if (found[i].ok && !strcmp(found[i].id, id)) return &found[i].man;
    return NULL;
}

int modrt_tests_row(int k, const char **id, const char **root, const char **why) {
    for (int i = 0; i < nrows; i++) {
        if (rows[i].system || k--) continue;
        *id = rows[i].id, *root = rows[i].root[0] ? rows[i].root : rows[i].chosen ? rows[i].chosen->path : "", *why = rows[i].why;
        const int st = __atomic_load_n(&rows[i].state, __ATOMIC_ACQUIRE);
        return st == ROW_RUNNING || st == ROW_CONTENT ? 1 : st == ROW_PENDING ? 0 : -1;   /* (a mod with no script: its files) */
    }
    return -2;
}

int modrt_runs(const char *id) {
    const Row *r = row_of(id);
    return r && __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == ROW_RUNNING;
}

int modrt_rows_restart(const char *id) {
    Row *r = row_of(id);
    if (!r || !r->chosen || r->rt) return 0;
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    if (s != ROW_FAILED && s != ROW_STOPPED) return 0;
    set_state(r, ROW_PENDING, NULL);
    want_start = 1;
    return 1;
}

void modrt_rows_granted(const char *id, lsapi_perm_bits bits) {
    Row *r = row_of(id);
    if (!r) return;
    r->granted |= bits;
    if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == ROW_WAITS && r->chosen) prepare(r);
}

int modrt_stats(int k, char *id, size_t id_cap, ModRtStats *out, int *folder) {
    int seen = 0;
    for (int i = 0; i < nrows; i++) {
        if (__atomic_load_n(&rows[i].state, __ATOMIC_ACQUIRE) != ROW_RUNNING || seen++ != k) continue;
        snprintf(id, id_cap, "%s", rows[i].id);
        while (__atomic_test_and_set(&stats_lock, __ATOMIC_ACQUIRE)) {}
        *out = rows[i].stats;
        __atomic_clear(&stats_lock, __ATOMIC_RELEASE);
        *folder = rows[i].chosen && !rows[i].chosen->package;
        return 1;
    }
    return 0;
}

static int page_of(const char *id, MkwVkModPage *out, char *version, size_t version_cap, char *note, size_t note_cap);

/* (version 46: called on the main thread alone, by host/mods.c's snapshot of the Mods tab, which copies every string it
   points to, the row's why among them, before the thread goes on to anything that rewrites the rows: a reload, a switch.
   A version 45 renderer called it from the menu's thread through hos_mod_page, racing those rewrites) */
int modrt_page(const char *id, MkwVkModPage *out) {
    static char version[24], note[400];
    return page_of(id, out, version, sizeof version, note, sizeof note);
}

/* (longshot) longshot/mods inspect()'s rows (host/modapi/inspect.c), on the main thread: the page's state, with its own
   buffers (the menu's thread has modrt_page's) */
int modrt_inspect_row(int k, ModRtInspectRow *out, char *version, size_t version_cap, char *note, size_t note_cap) {
    if (k < 0 || k >= nrows) return 0;
    Row *r = &rows[k];
    MkwVkModPage pg;
    memset(out, 0, sizeof *out);
    out->id = r->id;
    out->system = r->system, out->required = r->required;
    if (page_of(r->id, &pg, version, version_cap, note, note_cap)) {
        out->name = pg.name, out->version = pg.version, out->status = pg.status, out->why = pg.state;
        out->live = pg.live, out->can_restart = pg.can_restart;
    } else {
        const Found *f = NULL;
        for (int i = 0; i < nfound && !f; i++)
            if (!strcmp(found[i].id, r->id)) f = &found[i];
        out->name = r->id, out->version = "", out->status = MKWVK_MOD_STATUS_NOT_LOADED;
        out->why = f ? f->why : (r->why[0] ? r->why : "");
    }
    out->can_reload = r->chosen && !r->chosen->package && !r->system &&
                      (r->rt || out->can_restart);
    out->rt = r->rt && !r->rt->stopped ? r->rt : NULL;
    if (r->rt) {
        out->faults = r->rt->faults_total, out->last_fault = r->rt->last_error, out->last_cost = r->rt->last_cost;
        out->slow = &r->rt->slow;
    } else {
        out->faults = r->kept_faults, out->last_fault = r->kept_fault, out->last_cost = r->kept_cost;
        out->slow = &r->kept_slow;
    }
    return 1;
}

int modrt_control_row(const char *id, ModRtControlRow *out) {
    const Row *r = id ? row_of(id) : NULL;
    memset(out, 0, sizeof *out);
    if (!r) return 0;
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    out->id = r->id;
    out->root = r->root[0] ? r->root : r->chosen ? r->chosen->path : "";
    out->chosen = r->chosen != NULL;
    out->folder = r->chosen && !r->chosen->package && !r->chosen->system;
    out->system = r->system || r->required || (r->chosen && r->chosen->system) || !strncmp(r->id, "system/", 7);
    out->live = r->live;
    out->running = s == ROW_RUNNING && r->rt && !r->rt->stopped;
    out->stopped = s == ROW_STOPPED || s == ROW_FAILED;
    out->waiting = s == ROW_WAITS;
    out->off = s == ROW_OFF || s == ROW_NOT_LOADED || s == ROW_BROKEN || s == ROW_CANNOT;
    out->switch_on = __atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE);
    out->granted = r->granted | r->start_grants | (r->rt ? r->rt->granted : 0);
    out->rt = out->running ? r->rt : NULL;
    return 1;
}

static int (*control_set)(const char *id, int on);
void modrt_control_hook(int (*set)(const char *id, int on)) { control_set = set; }
int modrt_control_set(const char *id, int on) { return control_set ? control_set(id, on) : -1; }

static int page_of(const char *id, MkwVkModPage *out, char *version, size_t version_cap, char *note, size_t note_cap) {
    char detail[8];
    const ModManifest *m = modrt_manifest(id);
    const Row *r = row_of(id);
    if (!m) return 0;
    memset(out, 0, sizeof *out);
    snprintf(version, version_cap, "%u.%u.%u", m->version.major, m->version.minor, m->version.patch);
    modrt_tab(id, detail, sizeof detail, note, note_cap);
    out->id = m->id, out->name = m->name ? m->name : m->id, out->version = version, out->author = m->author ? m->author : "";
    const int s = r ? __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) : ROW_OFF;
    const int on = r && (r->live ? __atomic_load_n(&r->switch_on, __ATOMIC_ACQUIRE) : r->enabled);
    out->state = note[0] ? note : on ? (r->live ? "Starts at the next frame." : "On: applies at the next start.") : "Off.";
    out->running = s == ROW_RUNNING;
    out->live = r && r->live;
    out->can_restart = r && r->chosen && (s == ROW_STOPPED || s == ROW_FAILED);
    switch (s) {
    case ROW_PENDING: out->status = MKWVK_MOD_STATUS_STARTING; break;
    case ROW_RUNNING: out->status = MKWVK_MOD_STATUS_RUNNING; break;
    case ROW_WAITS: out->status = MKWVK_MOD_STATUS_WAITING; break;
    case ROW_STOPPED: out->status = MKWVK_MOD_STATUS_STOPPED; break;
    case ROW_FAILED: out->status = MKWVK_MOD_STATUS_FAILED; break;
    case ROW_NOT_LOADED:
    case ROW_BROKEN: out->status = MKWVK_MOD_STATUS_NOT_LOADED; break;
    case ROW_CANNOT: out->status = MKWVK_MOD_STATUS_CANNOT; break;
    case ROW_CONTENT: out->status = MKWVK_MOD_STATUS_FILES; break;
    default: out->status = on && r->live ? MKWVK_MOD_STATUS_STARTING : MKWVK_MOD_STATUS_OFF; break;
    }
    out->settings = modrt_setting_rows(id);   /* (its declared settings, and the Sound volume row: settings.c) */
    out->permissions = m->npermissions + m->noptional_permissions;
    if (r && out->running) {
        while (__atomic_test_and_set(&stats_lock, __ATOMIC_ACQUIRE)) {}
        out->frame_ms = (double)r->stats.frame_ns / 1e6, out->frame_avg_ms = (double)r->stats.frame_avg_ns / 1e6;
        __atomic_clear(&stats_lock, __ATOMIC_RELEASE);
    }
    return 1;
}
