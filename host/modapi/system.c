/* System mods (docs/modding/system-mods.md): the script mods that ship with Longshot, in the repository's modapi/system/,
   installed by the build into the game folder's system_mods/<name>/ (nx2/make_game.py ship_system_mods), and loaded from
   there only, before the player's mods, under the ids "system/<name>". They hold what no mod the player installs can:
   no permission prompt, and the system-only permissions (mods.inspect, mods.control: modapi/schema/api.toml).

   Trust is never the manifest's own claim. A folder of system_mods/ is a system mod only when
     - its name is in the table the build compiled into the game (host/modapi/system_mods.h, written by modapi/generate.py
       from the checkout's modapi/system/), and
     - its files, every one of them, hash to that table's entry (nx2/system_mods.py tree_hash: sha256 over
       "<rel>\n<sha256 of the file>\n" for each file, sorted bytewise): a file added, changed or left out, a link, a folder
       copied in by hand, fails it.
   Then the loader reads its mod.json with MOD_MANIFEST_SYSTEM (the only reader that takes a system/ id) and checks that its
   id is "system/<name>". A folder of system_mods/ that is not in the table is never read: the log says so, loudly. The
   hash is checked again before each start of the mod (a Start again, a restart), so files changed while the game runs are
   not run with its trust. Whoever can write the game folder can also change the game itself; what this stops is a mod the
   player installs, or copies in, passing for one of Longshot's own.

   Paths are UTF-8 (the W functions on Windows). Runs on host/mods.c's thread at the start (modrt_system_scan), and on the main thread at a start (modrt_system_verify).
   With no mod of the player's and no system mod that loads without one ("always", or the Discord status's "with-presence"
   while HOS_DISCORD lets it run), nothing here reads a file. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>   /* (the W functions, over UTF-8 paths converted here: never the ANSI code page) */
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#include "modrt_internal.h"
#include "modrt.h"
#include "mod_archive.h"
#include "system_mods.h"
#ifndef LONGSHOT_ENV_H   /* (env_on_or: the switches' one rule) */
#include "../../gpu/vk/compat/longshot_env.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SYSTEM_FILES 256              /* files of one system mod, at most */
#define SYSTEM_DEPTH 8                /* folders deep */
#define SYSTEM_FILE_MAX (4u << 20)    /* a file's bytes (nx2/system_mods.py FILE_MAX) */

#ifdef MODRT_SYSTEM_TEST
/* (tests/modrt_test.c's table: a game-free test trusts the mods it made, by their hash, as a build's table does) */
extern const ModRtSystemMod *modrt_system_test_table;
extern int modrt_system_test_count;
#define TABLE modrt_system_test_table
#define COUNT modrt_system_test_count
#else
#define TABLE modrt_system_mods
#define COUNT MODRT_SYSTEM_MODS
#endif

static const ModRtSystemMod *entry_of(const char *name) {
#ifdef MODRT_SYSTEM_TEST
    (void)modrt_system_mods;
#endif
    for (int i = 0; i < COUNT; i++)
        if (TABLE[i].name && !strcmp(TABLE[i].name, name)) return &TABLE[i];
    return NULL;
}

/* ---- a folder's entries, by UTF-8 name: on Windows through the W functions, elsewhere through readdir and lstat ---- */

enum { ENT_FILE, ENT_DIR, ENT_OTHER };   /* ENT_OTHER: a link (a reparse point), a device, a FIFO... */

/* Calls each(name, kind, user) for every entry of dir but "." and "..", until it returns 0: 1 when the folder was read */
static int list_dir(const char *dir, int (*each)(const char *name, int kind, void *user), void *user) {
#ifdef _WIN32
    char pattern[1200];
    if (snprintf(pattern, sizeof pattern, "%s\\*", dir) >= (int)sizeof pattern) return 0;
    for (char *p = pattern; *p; p++)
        if (*p == '/') *p = '\\';
    const int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pattern, -1, NULL, 0);
    wchar_t *w = wn > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)wn) : NULL;
    if (!w || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pattern, -1, w, wn)) {
        free(w);
        return 0;
    }
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(w, &fd);
    free(w);
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[600];
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, fd.cFileName, -1, name, sizeof name, NULL, NULL)) {
            if (!each("", ENT_OTHER, user)) break;   /* (a name that is not UTF-8, or too long: never one we shipped) */
            continue;
        }
        const int kind = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? ENT_OTHER
                         : (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? ENT_DIR : ENT_FILE;
        if (!each(name, kind, user)) break;
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return 1;
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char path[1200];
        struct stat st;
        int kind = ENT_OTHER;
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) < (int)sizeof path && !lstat(path, &st))
            kind = S_ISDIR(st.st_mode) ? ENT_DIR : S_ISREG(st.st_mode) ? ENT_FILE : ENT_OTHER;
        if (!each(e->d_name, kind, user)) break;
    }
    closedir(d);
    return 1;
#endif
}

/* A folder that is there and is not a link */
static int is_dir(const char *path) {
#ifdef _WIN32
    const int wn = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    wchar_t *w = wn > 0 ? (wchar_t *)malloc(sizeof *w * (size_t)wn) : NULL;
    DWORD at = INVALID_FILE_ATTRIBUTES;
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, w, wn)) at = GetFileAttributesW(w);
    free(w);
    return at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY) && !(at & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    struct stat st;
    return !lstat(path, &st) && S_ISDIR(st.st_mode);
#endif
}

typedef struct {
    char **rel;
    int n, cap;
    int too_many, odd;   /* past SYSTEM_FILES or SYSTEM_DEPTH; an entry that is not a plain file or folder */
} Files;

static void files_free(Files *f) {
    for (int i = 0; i < f->n; i++) free(f->rel[i]);
    free(f->rel);
}

static void walk(const char *dir, const char *rel, int depth, Files *out);

typedef struct {
    const char *dir, *rel;
    int depth;
    Files *out;
} WalkAt;

static int walk_one(const char *n, int kind, void *user) {
    WalkAt *w = (WalkAt *)user;
    Files *out = w->out;
    char path[1200], sub[600];
    if (!*n || kind == ENT_OTHER || snprintf(path, sizeof path, "%s/%s", w->dir, n) >= (int)sizeof path ||
        snprintf(sub, sizeof sub, "%s%s%s", w->rel, *w->rel ? "/" : "", n) >= (int)sizeof sub) {
        out->odd = 1;   /* (a link, a device, a name that cannot be read: it fails the hash. A dot file counts too: not shipped) */
        return 1;
    }
    if (kind == ENT_DIR) {
        walk(path, sub, w->depth + 1, out);
        return 1;
    }
    if (out->n >= SYSTEM_FILES) {
        out->too_many = 1;
        return 0;
    }
    if (out->n == out->cap) {
        const int cap = out->cap ? out->cap * 2 : 32;
        char **g = (char **)realloc(out->rel, sizeof *g * (size_t)cap);
        if (!g) {
            out->odd = 1;
            return 0;
        }
        out->rel = g, out->cap = cap;
    }
    char *copy = (char *)malloc(strlen(sub) + 1);
    if (!copy) {
        out->odd = 1;
        return 0;
    }
    memcpy(copy, sub, strlen(sub) + 1);
    out->rel[out->n++] = copy;
    return 1;
}

static void walk(const char *dir, const char *rel, int depth, Files *out) {
    if (depth > SYSTEM_DEPTH) {
        out->too_many = 1;
        return;
    }
    WalkAt w = {dir, rel, depth, out};
    if (!list_dir(dir, walk_one, &w)) out->odd = 1;
}

static int rel_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The tree hash of the folder's files (nx2/system_mods.py tree_hash): 1 with hex, or 0 with why */
static int tree_hash(const char *folder, char hex[65], char *why, size_t why_cap) {
    Files f;
    memset(&f, 0, sizeof f);
    walk(folder, "", 0, &f);
    int ok = 1;
    if (f.too_many) ok = 0, snprintf(why, why_cap, "it has more than %d files or %d folders deep", SYSTEM_FILES, SYSTEM_DEPTH);
    else if (f.odd) ok = 0, snprintf(why, why_cap, "it holds a link, or a name too long to read");
    else if (!f.n) ok = 0, snprintf(why, why_cap, "its folder is empty, or cannot be read");
    char *list = NULL;
    size_t len = 0, cap = 0;
    if (ok) qsort(f.rel, (size_t)f.n, sizeof *f.rel, rel_cmp);
    for (int i = 0; ok && i < f.n; i++) {
        size_t n = 0;
        char fwhy[300];
        /* (read as a mod's module is read: inside its folder, never through a link, at every part of the path) */
        char *data = modrt_read_file(folder, f.rel[i], SYSTEM_FILE_MAX, &n, fwhy, sizeof fwhy);
        if (!data) {
            snprintf(why, why_cap, "%s", fwhy);
            ok = 0;
            break;
        }
        char fh[65];
        mod_sha256(data, n, fh);
        free(data);
        const size_t need = strlen(f.rel[i]) + 1 + 64 + 1;
        if (len + need + 1 > cap) {
            const size_t c = (len + need + 1) * 2;
            char *g = (char *)realloc(list, c);
            if (!g) {
                snprintf(why, why_cap, "out of memory");
                ok = 0;
                break;
            }
            list = g, cap = c;
        }
        len += (size_t)snprintf(list + len, cap - len, "%s\n%s\n", f.rel[i], fh);
    }
    if (ok) mod_sha256(list ? list : "", len, hex);
    free(list);
    files_free(&f);
    return ok;
}

/* Whether the folder is the system mod `name` of this build: 1, or 0 with why */
static int check(const char *folder, const char *name, char *why, size_t why_cap) {
    const ModRtSystemMod *e = entry_of(name);
    if (!e) return snprintf(why, why_cap, "it is not one of this Longshot's built-in mods"), 0;
    char hex[65], hwhy[300];
    if (!tree_hash(folder, hex, hwhy, sizeof hwhy))
        return snprintf(why, why_cap, "its files are not the ones this Longshot's build installed (%s)", hwhy), 0;
    if (strcmp(hex, e->sha256))
        return snprintf(why, why_cap, "its files are not the ones this Longshot's build installed (their hash is %.16s, the "
                        "build's %.16s): a file was changed, added or removed since", hex, e->sha256), 0;
    return 1;
}

int modrt_system_verify(const char *folder, const char *name, char *why, size_t why_cap) {
    return check(folder, name, why, why_cap);
}

static int name_extra(const char *n, int kind, void *user) {
    (void)kind, (void)user;
    if (!entry_of(n))
        hos_log_at(MODRT_LOG_ERROR, "mods: system_mods/%s is not one of this Longshot's built-in mods: it is never loaded. "
                   "A built-in mod comes only with Longshot's own build; a mod of your own goes in the mods folder", n);
    return 1;
}

/* (longshot) the Discord status may run this game: HOS_DISCORD unset or on (host/discord_rpc.c hos_discord_wanted's rule;
   the parity gates' runs set it 0) */
static int presence_wanted(void) { return env_on_or("HOS_DISCORD", 1); }

/* whether the table's entry e is looked at this start: with a mod of the player's, every one; with none, one that loads
   without ("always"), and the Discord status's while it may run ("with-presence": found here, started only while a
   Discord client answers, host/discord_rpc.c) */
static int looked_at(const ModRtSystemMod *e, int player_mods) {
    if (!e->name) return 0;
    if (e->flags & MODRT_SYSTEM_PRESENCE) return presence_wanted();
    return player_mods || (e->flags & MODRT_SYSTEM_ALWAYS);
}

int modrt_system_presence(const char *id) {
    if (!id || strncmp(id, "system/", 7)) return 0;
    const ModRtSystemMod *e = entry_of(id + 7);
    return e && (e->flags & MODRT_SYSTEM_PRESENCE) && modrt_is_system(id);
}

static int scan(const char *game_dir, int player_mods, int presence_only,
                void (*add)(const char *id, const char *path, int on, int required));

int modrt_system_scan(const char *game_dir, int player_mods,
                      void (*add)(const char *id, const char *path, int on, int required)) {
    return scan(game_dir, player_mods, 0, add);
}

int modrt_system_scan_presence(const char *game_dir, void (*add)(const char *id, const char *path, int on, int required)) {
    return scan(game_dir, 0, 1, add);
}

/* presence_only: Safe start's, the Discord status's mods alone (and nothing said of a folder no build installed) */
static int scan(const char *game_dir, int player_mods, int presence_only,
                void (*add)(const char *id, const char *path, int on, int required)) {
#define LOOKED(e) (looked_at((e), player_mods) && (!presence_only || ((e)->flags & MODRT_SYSTEM_PRESENCE)))
    int wanted = 0;
    for (int i = 0; i < COUNT; i++) wanted |= LOOKED(&TABLE[i]);
    if (!wanted) return 0;   /* (a game with no mods of the player's: nothing is read, nothing logged; gate 5) */
    char base[1100];
    const size_t gl = strlen(game_dir);
    snprintf(base, sizeof base, "%s%ssystem_mods", game_dir, gl && (game_dir[gl - 1] == '/' || game_dir[gl - 1] == '\\') ? "" : "/");
    for (char *p = base; *p; p++)
        if (*p == '\\') *p = '/';
    int told = 0;
    /* what the folder holds that no build installed: named, never read */
    if (is_dir(base) && !presence_only) list_dir(base, name_extra, NULL);
    for (int i = 0; i < COUNT; i++) {
        const ModRtSystemMod *e = &TABLE[i];
        if (!LOOKED(e)) continue;
        char folder[1200], why[400];
        snprintf(folder, sizeof folder, "%s/%s", base, e->name);
        if (!is_dir(folder)) {
            hos_log_at(MODRT_LOG_ERROR, "mods: the built-in mod system/%s is not installed (%s is missing): the game folder was "
                       "not made by this Longshot's build", e->name, folder);
            continue;
        }
        const int ok = check(folder, e->name, why, sizeof why);
        const char *id = modrt_found_system(folder, e->name, ok ? NULL : why);
        if (!id) continue;
        if (add) add(id, folder, (e->flags & MODRT_SYSTEM_ON) != 0, (e->flags & MODRT_SYSTEM_REQUIRED) != 0);
        told++;
    }
    return told;
#undef LOOKED
}
