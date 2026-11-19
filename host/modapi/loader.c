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
static int part_ok(const char *p, size_t n) {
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
        if (!part_ok(p, n)) {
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
} Found;

enum { ROW_OFF, ROW_BROKEN, ROW_NOT_LOADED, ROW_CONTENT, ROW_WAITS, ROW_CANNOT, ROW_PENDING, ROW_RUNNING, ROW_FAILED, ROW_STOPPED };

typedef struct {
    char *id;
    int enabled, listed;
    char *version;          /* the pin */
    uint32_t granted;       /* the permissions mods.json grants it (bits of lsapi_permission) */
    char **granted_net;     /* the net:<origin> permissions mods.json grants it, as written there */
    int ngranted_net;
    const Found *chosen;    /* the version the resolver chose */
    int reason;             /* (ROW_NOT_LOADED) ModOffReason */
    char other[128];
    int state;              /* ROW_*: written by the main thread, read by the Mods tab's (__atomic) */
    char root[1024];        /* the folder the runtime reads (a package's unpacked folder) */
    uint32_t start_grants;
    uint32_t missing;       /* (ROW_WAITS) the permissions it waits for */
    int had_granted;        /* mods.json had a "granted" list for it: a prompt for more is an update's */
    char **start_origins;   /* the origins of its granted net:<origin> permissions, normalized (bnet_origin_of) */
    int nstart_origins;
    char why[320];          /* what the state says: written before the state */
    int load_order;         /* its place in the resolver's load order (dependencies first): mods start in it */
    ModRt *rt;
    ModRtStats stats;       /* its runtime's numbers at the last frame's end, for the menu's thread (stats_lock) */
} Row;

static Found *found;
static int nfound;
static Row *rows;
static int nrows;
static char cache_root[1024];
static int npending, phase_frame, phase_update;
static int want_start;      /* a row became ROW_PENDING since start_pending last found none (main thread) */
static char stats_lock;     /* the rows' stats, written at the frame's end and read by the menu's thread */

static char *dupstr(const char *s) {
    if (!s) return NULL;
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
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

/* Whether a folder with mod.json sits where its id says (docs/modding/manifest.md, Ids). The launcher installs a mod of the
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
    Found *grown = (Found *)realloc(found, sizeof *grown * (size_t)(nfound + 1));
    if (!grown) goto out_of_memory;
    found = grown;
    found[nfound++] = f;
    return f.id;
out_of_memory:
    if (f.ok) mod_manifest_free(&f.man);
    free(f.path), free(f.rel), free(f.text), free(f.id);
    return NULL;
}

void modrt_listed(const char *id, int enabled, const char *version_json, const char *granted_json) {
    Row *r = row_of(id);
    if (!r) {
        Row *grown = (Row *)realloc(rows, sizeof *grown * (size_t)(nrows + 1));
        if (!grown) return;
        rows = grown;
        r = &rows[nrows++];
        memset(r, 0, sizeof *r);
        if (!(r->id = dupstr(id))) {
            nrows--;
            return;
        }
    }
    r->listed = 1;
    r->enabled = enabled;
    /* (listed again: its grants are mods.json's now, not added to the last) */
    r->granted = 0;
    for (int i = 0; i < r->ngranted_net; i++) free(r->granted_net[i]);
    free(r->granted_net);
    r->granted_net = NULL, r->ngranted_net = 0;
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
                    if (!strcmp(e->str, lsapi_permissions[p].name)) r->granted |= 1u << p;
                /* (an origin's grant, net:wss://...: kept as written, matched against the manifest's at the start) */
                if (e->type == MOD_JSON_STRING && !strncmp(e->str, "net:", 4) && strcmp(e->str, "net:*")) {
                    char **grown = (char **)realloc(r->granted_net, sizeof *grown * (size_t)(r->ngranted_net + 1));
                    if (grown && (grown[r->ngranted_net] = dupstr(e->str))) r->ngranted_net++;
                    if (grown) r->granted_net = grown;
                }
            }
        mod_json_free(g);
    }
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

/* Whether the player granted this manifest permission: a bit, or for net:<origin> that very origin */
static int row_granted(const Row *r, uint32_t have, const char *name, int p) {
    if (p != LSAPI_PERM_NET_ORIGIN) return (int)(have >> p & 1u);   /* (have: perms.c's, mods.json's and the answers since) */
    /* (compared as origins: "net:wss://x.org:443" granted is "net:wss://x.org" declared, as the engine compares them) */
    char want[300], got[300];
    const char *rest = NULL;
    const int norm = bnet_origin_of(name + 4, want, sizeof want, &rest) && !*rest;
    for (int i = 0; i < r->ngranted_net; i++) {
        if (!strcmp(r->granted_net[i], name)) return 1;
        if (norm && bnet_origin_of(r->granted_net[i] + 4, got, sizeof got, &rest) && !*rest && !strcmp(got, want)) return 1;
    }
    return 0;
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
   ones not granted */
static uint32_t grants_now(const Row *r, uint32_t *lacks) {
    const ModManifest *m = &r->chosen->man;
    const uint32_t have = modrt_perms_granted(r->id);   /* (perms.c is the source of truth; r->granted is what mods.json said) */
    uint32_t grants = 0;
    *lacks = 0;
    for (int i = 0; i < m->npermissions; i++) {
        const int p = permission_of(m->permissions[i]);
        if (p && row_granted(r, have, m->permissions[i], p)) grants |= 1u << p;
        else if (p) *lacks |= 1u << p;
    }
    for (int i = 0; i < m->noptional_permissions; i++) {
        const int p = permission_of(m->optional_permissions[i]);
        if (p && row_granted(r, have, m->optional_permissions[i], p)) grants |= 1u << p;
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
    if (!m->entry || !*m->entry) {
        set_state(r, ROW_CANNOT, "mod.json names no \"entry\" module");
        return 0;
    }
    char unknown[160] = "", missing[160] = "", listed[200] = "";
    size_t u = 0, k = 0, l = 0;
    uint32_t grants = 0, lacks = 0;
    const uint32_t have = modrt_perms_granted(r->id);   /* (perms.c is the source of truth; r->granted is what mods.json said) */
#define ADD(buf, at, ...) (at += (size_t)snprintf(buf + at, at < sizeof buf ? sizeof buf - at : 0, __VA_ARGS__), \
                           at = at < sizeof buf ? at : sizeof buf - 1)
    for (int i = 0; i < m->npermissions; i++) {
        const int p = permission_of(m->permissions[i]);
        if (!p) ADD(unknown, u, "%s%s", u ? ", " : "", m->permissions[i]);
        else if (!row_granted(r, have, m->permissions[i], p))
            ADD(missing, k, "%s%s", k ? ", " : "", m->permissions[i]), lacks |= 1u << p;
        else grants |= 1u << p;
        if (p == LSAPI_PERM_NET_ORIGIN && row_granted(r, have, m->permissions[i], p)) keep_origin(r, m->permissions[i]);
        if (p) ADD(listed, l, "%s\"%s\"", l ? ", " : "", m->permissions[i]);
    }
#undef ADD
    for (int i = 0; i < m->noptional_permissions; i++) {
        const int p = permission_of(m->optional_permissions[i]);
        if (p && row_granted(r, have, m->optional_permissions[i], p)) {
            grants |= 1u << p;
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
    r->start_grants = grants;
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
    set_state(r, ROW_PENDING, NULL);
    npending++;
    want_start = 1;
    hos_log_at(MODRT_LOG_INFO, "mods: %s %u.%u.%u: its script starts at the first frame (%s, in %s)", r->id,
               m->version.major, m->version.minor, m->version.patch, m->entry, r->root);
    return 1;
}

void modrt_resolve(const char *cache_dir) {
    if (!nfound) return;
    snprintf(cache_root, sizeof cache_root, "%s", cache_dir ? cache_dir : "");
    /* every manifest there, once: a folder wins over packages of its id (spec 5.5), and of two of one id and version the
       first found */
    const ModManifest **installed = (const ModManifest **)calloc((size_t)nfound + 1, sizeof *installed);
    ModListEntry *list = (ModListEntry *)calloc((size_t)nrows + 1, sizeof *list);
    const char **features = (const char **)calloc(LSAPI_FEATURE_COUNT, sizeof *features);
    if (!installed || !list || !features) {
        free(installed), free(list), free(features);
        hos_log_at(MODRT_LOG_ERROR, "mods: out of memory: no manifest mod loads");
        return;
    }
    int ninstalled = 0, nlist = 0, nfeatures = 0;
    for (int i = 0; i < nfound; i++) {
        const Found *f = &found[i];
        if (!f->ok) continue;
        int shadowed = 0;
        for (int j = 0; j < nfound && !shadowed; j++) {
            const Found *g = &found[j];
            if (j == i || !g->ok || strcmp(g->id, f->id)) continue;
            /* (two folders of one id: the first, whatever their versions, so the folder host/mods.c serves files from is
               the one whose script runs; two packages of one id and version: the first) */
            shadowed = (f->package && !g->package) || (!f->package && !g->package && j < i) ||
                       (f->package && g->package && j < i && !mod_version_cmp(f->man.version, g->man.version));
        }
        if (shadowed) hos_log_at(MODRT_LOG_INFO, "mods: %s: %s is left out (%s)", f->id, f->rel,
                                 f->package ? "a folder of the same id wins over a package" : "found twice; the first counts");
        else installed[ninstalled++] = &f->man;
    }
    for (int i = 0; i < nrows; i++) {
        Row *r = &rows[i];
        const Found *any = NULL;
        for (int k = 0; k < nfound && !any; k++)
            if (!strcmp(found[k].id, r->id)) any = &found[k];
        if (any && !any->ok) {   /* (its mod.json could not be read: never resolved, whatever the switch) */
            set_state(r, ROW_BROKEN, "%s", any->why);
            continue;
        }
        if (!r->enabled) {
            set_state(r, ROW_OFF, NULL);
            continue;
        }
        list[nlist++] = (ModListEntry){r->id, 1, r->version};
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
    if (!modrt_release(&in.longshot.major, &in.longshot.minor, &in.longshot.patch))
        hos_log_at(MODRT_LOG_INFO, "mods: this Longshot's release (%s) is not a version: a mod that names a longshot version "
                   "it needs does not load", hos_version());
    in.api_major = LSAPI_VERSION_MAJOR, in.api_minor = LSAPI_VERSION_MINOR;
    in.game_build = bn ? build : NULL;
    in.features = features, in.nfeatures = nfeatures;
    ModResolveResult out;
    memset(&out, 0, sizeof out);
    if (nlist && !mod_resolve(&in, &out)) {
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
    free(installed), free(list), free(features);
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

int modrt_loads(const char *id) {
    const Row *r = row_of(id);
    if (!r || !r->chosen) return 0;
    const int s = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    return s != ROW_OFF && s != ROW_BROKEN && s != ROW_NOT_LOADED;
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
        uint32_t lacks = 0;
        r->start_grants = grants_now(r, &lacks);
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
        ModRt *m = modrt_create(r->id, r->root, r->start_grants, MODRT_HEAP_LIMIT, why, sizeof why);
        if (m) {   /* (what working with others needs before the entry runs: its imports and its grants; together.h) */
            m->man = man;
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
        if (!r->chosen->package) modrt_dev_watch(r->id, r->root, man->entry);   /* (dev mode: a folder reloads when it changes, even after a
                                                                         reload's entry failed) */
        if (!m) {
            set_state(r, ROW_FAILED, "%s", why);
            hos_log_at(MODRT_LOG_WARN, "script runtime: %s did not start: %s", r->id, why);
            return 1;
        }
        r->rt = m;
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
    for (int i = 0; i < nrows; i++)
        if (rows[i].rt == m) {
            rows[i].rt = NULL;
            while (__atomic_test_and_set(&stats_lock, __ATOMIC_ACQUIRE)) {}
            memset(&rows[i].stats, 0, sizeof rows[i].stats);
            __atomic_clear(&stats_lock, __ATOMIC_RELEASE);
            if (m->reloading) {   /* (dev mode: started again at the next frame, its entry module afresh: host/modapi/dev.c) */
                set_state(&rows[i], ROW_PENDING, NULL);
                want_start = 1;
                continue;
            }
            if (!modrt_dev_mode()) modrt_dev_watch(rows[i].id, NULL, NULL);   /* (dev mode: still watched, its next change
                                                                                  starts it again: modrt_rows_restart) */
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

/* The frame's order, written once here (on_frame, then on_update) and described in docs/modding/api-schema.md's "The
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
    if (!modrt_nrunning) return;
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

static void on_update(void *user, uint64_t frame) {
    (void)user;
    if (!game_phase_on_thread(GAME_PHASE_ACQUIRE)) return;
    if (!modrt_nrunning) {   /* (the snapshots the renderer gave back after the last mod went: freed, one load when none) */
        modui_frame_end();
        modrt_input_settle();   /* (nothing of a mod's input left: the game's own read and mouse; a few loads when none) */
        modrt_actors_frame();   /* (the last mod gone: the actors' site off, and its rules out of the game: a load each) */
        modrt_rules_frame();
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
    modrt_actors_frame();   /* (actors.removed, spawned and died, orders 5 to 7: after the items'; host/modapi/actors.c) */
    modrt_settings_fire();  /* (settings.changed, order 8: host/modapi/settings.c) */
    modrt_perms_fire();     /* (permissions.changed, order 9: host/modapi/perms.c) */
    modrt_input_frame();    /* (the actions' and the pointer's events, orders 10 to 12, then the pad's filters: input.c) */
    modtogether_frame();    /* (calls between mods and their answers, mods' events, registries, the network, workers) */
    modui_update_end();     /* (each mod's UI batch, once, after its update listeners: longshot/ui's requestFlush) */
    modrt_writes_apply();   /* (the frame's writes, after every update listener: host/modapi/writes.c) */
    modrt_rules_frame();    /* (the rules added or removed this frame, to the game's table: host/modapi/rules.c) */
    modrt_dev_frame();      /* (dev.reloading, order 13, and the reloads: stopped here, reaped below, started next frame) */
    modrt_frame_end();
    publish_stats();
    modrt_reap(on_gone);
    modrt_input_settle();   /* (after the reap: a stopped mod's filters and consumed buttons are no longer the game's read) */
    modui_frame_end();   /* (after the reap: a stopped mod's UI is gone from the snapshot the frame it stops) */
}

void modrt_start(void) {
    int waits = 0;   /* (a mod that waits for the player's grant may start once the prompt is answered) */
    for (int i = 0; i < nrows; i++) waits |= __atomic_load_n(&rows[i].state, __ATOMIC_ACQUIRE) == ROW_WAITS;
    if ((!npending && !waits) || phase_frame) return;
    /* (orders 100 and 110: the script runtime's, after the engine's own 0 to 99; host/game/phases.h) */
    phase_frame = game_phase_add(GAME_PHASE_ACQUIRE, 100, on_frame, NULL);
    phase_update = phase_frame ? game_phase_add(GAME_PHASE_ACQUIRE, 110, on_update, NULL) : 0;
    if (phase_frame && phase_update) return;
    if (phase_frame) game_phase_remove(phase_frame);
    phase_frame = 0;
    for (int i = 0; i < nrows; i++)
        if (rows[i].state == ROW_PENDING) set_state(&rows[i], ROW_FAILED, "the frame's phase table is full");
    hos_log_at(MODRT_LOG_ERROR, "script runtime: the acquire phase's table is full: no script mod starts");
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
    case ROW_WAITS: ADD(note, note_cap, "Not started: %s.", r->why); break;
    case ROW_CANNOT: ADD(note, note_cap, "Not started: %s.", r->why); break;
    case ROW_PENDING: ADD(note, note_cap, "Starts at the first frame."); break;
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

void modrt_rows_granted(const char *id, uint32_t bits) {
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

int modrt_page(const char *id, MkwVkModPage *out) {
    static char version[24], detail[8], note[400];
    const ModManifest *m = modrt_manifest(id);
    const Row *r = row_of(id);
    if (!m) return 0;
    memset(out, 0, sizeof *out);
    snprintf(version, sizeof version, "%u.%u.%u", m->version.major, m->version.minor, m->version.patch);
    modrt_tab(id, detail, sizeof detail, note, sizeof note);
    out->id = m->id, out->name = m->name ? m->name : m->id, out->version = version, out->author = m->author ? m->author : "";
    out->state = note[0] ? note : r && r->enabled ? "On: applies at the next start." : "Off.";
    out->running = r && __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) == ROW_RUNNING;
    out->settings = m->nsettings;
    out->permissions = m->npermissions + m->noptional_permissions;
    if (r && out->running) {
        while (__atomic_test_and_set(&stats_lock, __ATOMIC_ACQUIRE)) {}
        out->frame_ms = (double)r->stats.frame_ns / 1e6, out->frame_avg_ms = (double)r->stats.frame_avg_ns / 1e6;
        __atomic_clear(&stats_lock, __ATOMIC_RELEASE);
    }
    return 1;
}
