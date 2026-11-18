/* (longshot, ported from Hookshot 0e264748, NotRexed) Save backups outside the game folder.

   A game started without the launcher keeps its saves in the game folder (user\save), and the launcher's builds before the
   shared folder did too: uninstalling to update, building into a new folder or deleting the old one took them along. A
   deleted or broken save in the shared folder is gone as well.

   So the game keeps copies itself, in the folder the launcher and scripts/longshot_saves.py already back saves up to
   (docs/saves.md): %LOCALAPPDATA%\Longshot\oot-save-backups on Windows, $XDG_DATA_HOME/longshot/save-backup on Linux. A backup
   is a folder named game-YYYYmmdd-HHMMSS holding a copy of the save folder, as the launcher's own (<command>-<name>-<time>)
   are, so one goes back the same way: its contents into the save folder. One is made at each start and after the game
   commits its save data (at most every 20 s), only when something in the save folder is newer than the last one; the 20
   newest game- folders are kept, and the launcher's and the script's are never touched.

   A start whose save folder holds no file at all (a new game folder, one built again from nothing, a reinstall) and that
   finds a backup copies the newest one in before the game reads its saves, and says so in the log. A folder that has saves
   is never touched: a backup is only ever read into an empty one.

   Only the player's own saves: the user folder the game picks by itself, or on Windows the launcher's %APPDATA%\Longshot.
   A run given another --user (a test's, the farm's, a second profile) makes and restores none, nor does a scripted run
   (HOS_HEADLESS, HOS_CONTROL), so a test's saves never become the newest backup and a test's new save is never filled
   with a player's. HOS_SAVE_BACKUPS=<folder> names another place and lifts the user-folder rule (a portable launcher's
   own folder). HOS_SAVE_BACKUP=0: no backups; HOS_SAVE_RESTORE=0: no restore. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "save_backup.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

#ifdef _WIN32
#define SEP_S "\\"
#else
#define SEP_S "/"
#endif
#define PATH_CAP 1024

void hos_log(const char *fmt, ...);

enum { KEEP = 20 };
#define COMMIT_GAP_MS 20000ull
#define PREFIX "game-"

static int allowed;   /* (hos_save_backup_start: this run's saves are the player's own) */

/* whether name is a switch set to off ("0", "off", ...); unset: on */
static int switched_off(const char *name) {
    const char *v = getenv(name);
    return v && env_value_off(v);
}
static int own_place(void) {
    const char *own = getenv("HOS_SAVE_BACKUPS");
    return own && *own;
}

static int is_dir(const char *p) {
    const DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* every folder of path made (its parents first) */
static void make_dirs(const char *path) {
    char p[PATH_CAP];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '\\' && *s != '/') continue;
        const char c = *s;
        *s = 0;
        if (s[-1] != ':') CreateDirectoryA(p, NULL);
        *s = c;
    }
    CreateDirectoryA(p, NULL);
}

typedef void (*EachFn)(const char *path, int dir, void *user);
/* fn for each entry of dir (not . and ..) */
static void each(const char *dir, EachFn fn, void *user) {
    char pattern[PATH_CAP];
    snprintf(pattern, sizeof pattern, "%s" SEP_S "*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char p[PATH_CAP];
        snprintf(p, sizeof p, "%s" SEP_S "%s", dir, fd.cFileName);
        fn(p, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, user);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* the files under a folder, and the newest one's time */
typedef struct { unsigned files; time_t newest; } Stats;
static void stats_one(const char *path, int dir, void *user) {
    Stats *s = (Stats *)user;
    if (dir) {
        each(path, stats_one, user);
        return;
    }
    struct stat st;
    s->files++;
    if (stat(path, &st) == 0 && st.st_mtime > s->newest) s->newest = st.st_mtime;
}
static Stats tree_stats(const char *dir) {
    Stats s = {0, 0};
    if (is_dir(dir)) each(dir, stats_one, &s);
    return s;
}

static int copy_file(const char *from, const char *to) {
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    int ok = in && out;
    char buf[1 << 16];
    for (size_t n; ok && (n = fread(buf, 1, sizeof buf, in)) > 0;) ok = fwrite(buf, 1, n, out) == n;
    ok = ok && in && !ferror(in);
    if (in) fclose(in);
    if (out && fclose(out)) ok = 0;
    return ok;
}
typedef struct { const char *to; int ok; unsigned files; } Copy;
static void copy_one(const char *path, int dir, void *user) {
    Copy *c = (Copy *)user;
    const char *name = strrchr(path, SEP_S[0]);
    char dst[PATH_CAP];
    snprintf(dst, sizeof dst, "%s" SEP_S "%s", c->to, name ? name + 1 : path);
    if (dir) {
        CreateDirectoryA(dst, NULL);
        Copy sub = {dst, 1, 0};
        each(path, copy_one, &sub);
        c->ok &= sub.ok, c->files += sub.files;
    } else {
        c->ok &= copy_file(path, dst);
        c->files++;
    }
}
/* from's contents into to (made if missing); the files copied, -1 on a failure */
static int copy_tree(const char *from, const char *to) {
    make_dirs(to);
    Copy c = {to, 1, 0};
    each(from, copy_one, &c);
    return c.ok ? (int)c.files : -1;
}

static void delete_one(const char *path, int dir, void *user) {
    (void)user;
    if (dir) {
        each(path, delete_one, NULL);
        RemoveDirectoryA(path);
    } else {
#ifdef _WIN32
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);   /* (a read-only file is not deleted otherwise) */
#endif
        DeleteFileA(path);
    }
}
static void delete_tree(const char *dir) {
    each(dir, delete_one, NULL);
    RemoveDirectoryA(dir);
}

/* a backup's folder name: game-YYYYmmdd-HHMMSS, maybe -<n> after it; its time, 0: not one of the game's */
static time_t backup_time(const char *name) {
    int Y, M, D, h, m, s;
    const size_t pre = strlen(PREFIX);
    if (strncmp(name, PREFIX, pre) || strlen(name) < pre + 15 ||
        sscanf(name + pre, "%4d%2d%2d-%2d%2d%2d", &Y, &M, &D, &h, &m, &s) != 6)
        return 0;
    struct tm t = {0};
    t.tm_year = Y - 1900, t.tm_mon = M - 1, t.tm_mday = D, t.tm_hour = h, t.tm_min = m, t.tm_sec = s, t.tm_isdst = -1;
    return mktime(&t);
}

/* the game's backups in root, oldest first (their names sort by time) */
typedef struct { char names[64][40]; int n; } List;
static void list_one(const char *path, int dir, void *user) {
    List *l = (List *)user;
    const char *name = strrchr(path, SEP_S[0]);
    name = name ? name + 1 : path;
    if (!dir || !backup_time(name) || strstr(name, ".part") || l->n >= 64) return;
    snprintf(l->names[l->n++], sizeof l->names[0], "%s", name);
}
static int by_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
static void list_backups(const char *root, List *l) {
    l->n = 0;
    each(root, list_one, l);
    qsort(l->names, (size_t)l->n, sizeof l->names[0], by_name);
}

int hos_save_backups_dir(char *out, size_t cap) {
    if (own_place()) return snprintf(out, cap, "%s", getenv("HOS_SAVE_BACKUPS")) < (int)cap;
#ifdef _WIN32
    const char *base = getenv("LOCALAPPDATA");
    if (!base || !*base) return 0;
    return snprintf(out, cap, "%s\\Longshot\\oot-save-backups", base) < (int)cap;
#else
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (data && *data) return snprintf(out, cap, "%s/longshot/save-backup", data) < (int)cap;
    if (!home || !*home) return 0;
    return snprintf(out, cap, "%s/.local/share/longshot/save-backup", home) < (int)cap;
#endif
}

/* (Windows) a and b name one folder: case, slashes and a trailing separator aside */
static int same_folder(const char *a, const char *b) {
    size_t na = strlen(a), nb = strlen(b);
    while (na && (a[na - 1] == '\\' || a[na - 1] == '/')) na--;
    while (nb && (b[nb - 1] == '\\' || b[nb - 1] == '/')) nb--;
    if (na != nb) return 0;
    for (size_t i = 0; i < na; i++) {
        char x = a[i] == '/' ? '\\' : a[i], y = b[i] == '/' ? '\\' : b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
    }
    return 1;
}

/* whether this run's saves are the player's own: see the top */
static int players_own(const char *user_dir, int user_given) {
    if (env_on("HOS_HEADLESS") || getenv("HOS_CONTROL")) return 0;
    if (!user_given || own_place()) return 1;
#ifdef _WIN32
    const char *roaming = getenv("APPDATA");
    char launcher[PATH_CAP];
    return roaming && *roaming && snprintf(launcher, sizeof launcher, "%s\\Longshot", roaming) < (int)sizeof launcher &&
           same_folder(user_dir, launcher);
#else
    (void)same_folder;
    return 0;
#endif
}

void hos_save_backup_start(const char *user_dir, int user_given) {
    allowed = user_dir && players_own(user_dir, user_given);
    if (!allowed) return;
    hos_save_restore_if_empty(user_dir);
    hos_save_backup(user_dir, "at start");
}

int hos_save_backup(const char *user_dir, const char *why) {
    char save[PATH_CAP], root[PATH_CAP];
    if (!user_dir || switched_off("HOS_SAVE_BACKUP") || !hos_save_backups_dir(root, sizeof root)) return 0;
    snprintf(save, sizeof save, "%s" SEP_S "save", user_dir);
    const Stats now = tree_stats(save);
    if (!now.files) return 0;
    make_dirs(root);
    List *l = (List *)calloc(1, sizeof *l);
    if (!l) return 0;
    list_backups(root, l);
    /* (nothing written since the newest backup was made: no new one) */
    if (l->n && now.newest <= backup_time(l->names[l->n - 1])) {
        free(l);
        return 0;
    }
    char name[48], part[PATH_CAP], dst[PATH_CAP];
    const time_t t = time(NULL);
    struct tm tm = *localtime(&t);
    strftime(name, sizeof name, PREFIX "%Y%m%d-%H%M%S", &tm);
    snprintf(dst, sizeof dst, "%s" SEP_S "%s", root, name);
    for (int k = 2; is_dir(dst) && k < 100; k++) snprintf(dst, sizeof dst, "%s" SEP_S "%s-%d", root, name, k);
    snprintf(part, sizeof part, "%s.part", dst);
    delete_tree(part);
    const int files = copy_tree(save, part);
    if (files <= 0 || !MoveFileA(part, dst)) {
        delete_tree(part);
        hos_log("saves: the backup to %s could not be made (%s)", dst, files <= 0 ? "copying failed" : "renaming failed");
        free(l);
        return 0;
    }
    /* (the oldest past KEEP go: the list read before this one, so it counts once more) */
    for (int i = 0; i + KEEP <= l->n; i++) {
        char old[PATH_CAP];
        snprintf(old, sizeof old, "%s" SEP_S "%s", root, l->names[i]);
        delete_tree(old);
    }
    hos_log("saves: backed up %d files of %s to %s (%s)", files, save, dst, why ? why : "");
    free(l);
    return 1;
}

void hos_save_backup_on_commit(const char *user_dir) {
    static uint64_t last = 0;
    if (!allowed) return;
    const uint64_t now = GetTickCount64();
    if (last && now - last < COMMIT_GAP_MS) return;
    last = now;
    hos_save_backup(user_dir, "the game saved");
}

int hos_save_restore_if_empty(const char *user_dir) {
    char save[PATH_CAP], root[PATH_CAP];
    if (!user_dir || switched_off("HOS_SAVE_RESTORE") || !hos_save_backups_dir(root, sizeof root)) return 0;
    snprintf(save, sizeof save, "%s" SEP_S "save", user_dir);
    if (tree_stats(save).files) return 0;   /* (saves here: never touched) */
    List *l = (List *)calloc(1, sizeof *l);
    if (!l) return 0;
    list_backups(root, l);
    int restored = 0;
    for (int i = l->n - 1; i >= 0 && !restored; i--) {   /* (the newest that has files) */
        char from[PATH_CAP];
        snprintf(from, sizeof from, "%s" SEP_S "%s", root, l->names[i]);
        if (!tree_stats(from).files) continue;
        const int files = copy_tree(from, save);
        if (files > 0) {
            hos_log("saves: none in %s: the newest backup (%s, %d files) copied in", save, from, files);
            restored = 1;
        } else {
            hos_log("saves: none in %s, and the backup %s could not be copied in", save, from);
            break;
        }
    }
    free(l);
    return restored;
}
