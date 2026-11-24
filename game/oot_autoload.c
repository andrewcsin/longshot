/* (longshot) The Insert menu's Skip title screen row: start with the most recent compatible save without showing or
   pressing through the title, its save list or its confirmation.

   The game's title is Sequence/NormalTitle.module.ainb. As the game reads it, oot_title_graph.c keeps the title setup and
   UI teardown but points its button wait and result directly to the saved-game load. Once the title's game data is
   ready, oot_autoload_runtime.c selects the newest eligible slot the same way the save list does. The game then performs its own
   load. Every changed copy of the graph is restored once gameplay has remained active briefly, so the title sequence has
   finished releasing its readers and Back to title remains a title screen.

   With no save and caption, a partial or changed graph, or the option off, the file is untouched and the title
   behaves normally. The file hook runs on loader threads and this tick runs on controller-reading threads: the state and
   graph list are synchronized. */
#include "oot_autoload.h"
#include "oot_title_graph.h"
#include "game.h"
#include "game_host.h"
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#define SEP_S "\\"
#else
#include <dirent.h>
#define SEP_S "/"
#ifndef MAX_PATH
#define MAX_PATH 260
#endif
#endif

extern int hos_oot_player_seen(void);   /* (game/oot_tools.c) */

enum { kGiveUpMs = 120000, kRestoreDelayMs = 5000 };

static uint64_t file_time(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (uint64_t)st.st_mtime : 0;
}

/* A path built a part at a time, cut to fit (the game's folder can be long; nothing here may leave the buffer). */
static void path_part(char *path, size_t size, const char *part) {
    if (!path || !size) return;
    size_t used = strlen(path);
    if (used + 1 >= size) return;
    size_t copy = strlen(part);
    if (copy > size - used - 1) copy = size - used - 1;
    memcpy(path + used, part, copy);
    path[used + copy] = 0;
}
static void path_copy(char *path, size_t size, const char *text) {
    if (!path || !size) return;
    path[0] = 0, path_part(path, size, text);
}

/* A slot_* folder with a numeric suffix. The timestamp, not this number, decides which save is newest. In a path the
   suffix ends at its separator; as a directory name it ends at NUL. */
static int save_slot(const char *name, int in_path) {
    if (!name || strncmp(name, "slot_", 5)) return -1;
    const char *p = name + 5;
    if (*p < '0' || *p > '9') return -1;
    int value = 0;
    do {
        const int digit = *p++ - '0';
        if (value > (INT_MAX - digit) / 10) return -1;
        value = value * 10 + digit;
    } while (*p >= '0' && *p <= '9');
    return (in_path ? *p == '/' || *p == '\\' : *p == 0) ? value : -1;
}

static int is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

#ifdef _WIN32
/* The newest progress.sav in one profile's slots: the game writes a new save to a slot of its own choosing, so the file's
   mtime is the save's time. */
static uint64_t profile_save(const char *user_dir, const char *profile, char *path, size_t size) {
    char pattern[MAX_PATH];
    path_copy(pattern, sizeof pattern, user_dir);
    path_part(pattern, sizeof pattern, SEP_S "save" SEP_S);
    path_part(pattern, sizeof pattern, profile);
    path_part(pattern, sizeof pattern, SEP_S "slot_*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint64_t best = 0;
    char best_path[MAX_PATH] = "";
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || save_slot(fd.cFileName, 0) < 0) continue;
        char progress[MAX_PATH], caption[MAX_PATH];
        path_copy(progress, sizeof progress, user_dir);
        path_part(progress, sizeof progress, SEP_S "save" SEP_S);
        path_part(progress, sizeof progress, profile);
        path_part(progress, sizeof progress, SEP_S);
        path_part(progress, sizeof progress, fd.cFileName);
        path_part(progress, sizeof progress, SEP_S "progress.sav");
        path_copy(caption, sizeof caption, user_dir);
        path_part(caption, sizeof caption, SEP_S "save" SEP_S);
        path_part(caption, sizeof caption, profile);
        path_part(caption, sizeof caption, SEP_S);
        path_part(caption, sizeof caption, fd.cFileName);
        path_part(caption, sizeof caption, SEP_S "caption.sav");
        if (!is_file(caption)) continue;
        const uint64_t time = file_time(progress);
        if (time > best) {
            best = time;
            path_copy(best_path, sizeof best_path, progress);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    path_copy(path, size, best_path);
    return best;
}

uint64_t hos_oot_newest_save(const char *user_dir, char *path, size_t size) {
    if (!user_dir || !*user_dir) return 0;
    char pattern[MAX_PATH];
    path_copy(pattern, sizeof pattern, user_dir);
    path_part(pattern, sizeof pattern, SEP_S "save" SEP_S "*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint64_t best = 0;
    char best_path[MAX_PATH] = "";
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        char found[MAX_PATH];
        const uint64_t time = profile_save(user_dir, fd.cFileName, found, sizeof found);
        if (time > best) {
            best = time;
            path_copy(best_path, sizeof best_path, found);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    path_copy(path, size, best_path);
    return best;
}
#else
/* (Linux: the same, with the POSIX calls the rest of the host uses) */
static uint64_t profile_save(const char *user_dir, const char *profile, char *path, size_t size) {
    char dir[MAX_PATH];
    path_copy(dir, sizeof dir, user_dir);
    path_part(dir, sizeof dir, SEP_S "save" SEP_S);
    path_part(dir, sizeof dir, profile);
    DIR *d = opendir(dir);
    if (!d) return 0;
    uint64_t best = 0;
    char best_path[MAX_PATH] = "";
    struct dirent *e;
    while ((e = readdir(d))) {
        if (save_slot(e->d_name, 0) < 0) continue;
        char progress[MAX_PATH], caption[MAX_PATH];
        path_copy(progress, sizeof progress, dir);
        path_part(progress, sizeof progress, SEP_S);
        path_part(progress, sizeof progress, e->d_name);
        path_part(progress, sizeof progress, SEP_S "progress.sav");
        path_copy(caption, sizeof caption, dir);
        path_part(caption, sizeof caption, SEP_S);
        path_part(caption, sizeof caption, e->d_name);
        path_part(caption, sizeof caption, SEP_S "caption.sav");
        if (!is_file(caption)) continue;
        const uint64_t time = file_time(progress);
        if (time > best) {
            best = time;
            path_copy(best_path, sizeof best_path, progress);
        }
    }
    closedir(d);
    path_copy(path, size, best_path);
    return best;
}

uint64_t hos_oot_newest_save(const char *user_dir, char *path, size_t size) {
    if (!user_dir || !*user_dir) return 0;
    char dir[MAX_PATH];
    path_copy(dir, sizeof dir, user_dir);
    path_part(dir, sizeof dir, SEP_S "save");
    DIR *d = opendir(dir);
    if (!d) return 0;
    uint64_t best = 0;
    char best_path[MAX_PATH] = "";
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char found[MAX_PATH];
        const uint64_t time = profile_save(user_dir, e->d_name, found, sizeof found);
        if (time > best) {
            best = time;
            path_copy(best_path, sizeof best_path, found);
        }
    }
    closedir(d);
    path_copy(path, size, best_path);
    return best;
}
#endif

enum { ST_OFF, ST_WAIT_GRAPH, ST_GRAPH_CHANGED, ST_SAVE_PICKED, ST_FAILED, ST_PLAYER_SEEN, ST_DONE };
enum { MAX_GRAPHS = 4 };

typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t old_nodes[2];
} ChangedGraph;

static int initialized, state, slot, graph_lock, graph_count, restored;
static int64_t first_ms, player_ms;
static ChangedGraph changed[MAX_GRAPHS];

static int slot_from_path(const char *path) {
    const char *found = NULL;
    if (!path) return -1;
    for (const char *p = path; *p; p++)
        if (!strncmp(p, "slot_", 5)) found = p;
    return save_slot(found, 1);
}

static int ends_with_title(const char *path) {
    static const char tail[] = "/sequence/normaltitle.module.ainb";
    size_t n = 0, m = sizeof tail - 1;
    if (!path) return 0;
    while (path[n] && n < 4096) n++;
    if (n < m || n == 4096) return 0;
    for (size_t i = 0; i < m; i++) {
        char a = path[n - m + i], b = tail[i];
        if (a == '\\') a = '/';
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (a != b) return 0;
    }
    return 1;
}

static void graphs_take(void) {
    while (__atomic_exchange_n(&graph_lock, 1, __ATOMIC_ACQUIRE)) {}
}
static void graphs_give(void) { __atomic_store_n(&graph_lock, 0, __ATOMIC_RELEASE); }

static int move(int from, int to) {
    return __atomic_compare_exchange_n(&state, &from, to, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/* Once per start: the restart-only option and the newest eligible save. */
static int initialize(void) {
    int status = __atomic_load_n(&initialized, __ATOMIC_ACQUIRE);
    if (status == 2) return __atomic_load_n(&state, __ATOMIC_ACQUIRE) != ST_OFF;
    int expected = 0;
    if (__atomic_compare_exchange_n(&initialized, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        char path[MAX_PATH] = "";
        int chosen = -1;
        const int wanted = rx_option(HOS_OPT_SKIP_TITLE, 0) != 0;
        if (wanted && hos_oot_newest_save(hos_saves_root(), path, sizeof path))
            chosen = slot_from_path(path);
        if (chosen >= 0) {
            slot = chosen;
            first_ms = hos_now_ns() / 1000000;
            __atomic_store_n(&state, ST_WAIT_GRAPH, __ATOMIC_RELEASE);
            hos_log("skip title: direct load will use the newest compatible save, slot_%02d", chosen);
        } else if (wanted) {
            rx_option_set(HOS_OPT_SKIP_TITLE, 0);
            hos_log("skip title: no eligible save; turned the option off and kept the normal title screen");
            hos_oot_autoload_no_save();
        }
        __atomic_store_n(&initialized, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&initialized, __ATOMIC_ACQUIRE) == 1) {}
    }
    return __atomic_load_n(&state, __ATOMIC_ACQUIRE) != ST_OFF;
}

void hos_oot_autoload_reset(void) {
    initialized = state = slot = graph_lock = graph_count = restored = 0;
    first_ms = player_ms = 0;
    memset(changed, 0, sizeof changed);
}

int game_autoload_wants_file(const char *path) {
    return ends_with_title(path);
}

void game_autoload_file(const char *path, uint8_t *data, uint64_t got, uint64_t file_size) {
    if (got != file_size || got < 0x74 || got > 1024 * 1024 || !game_autoload_wants_file(path) || !initialize())
        return;
    int first = 0;
    char why[160];
    uint32_t old_nodes[2] = {0, 0};
    graphs_take();
    const int at = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
    if (at != ST_WAIT_GRAPH && at != ST_GRAPH_CHANGED) {
        graphs_give();
        return;
    }
    const int result = hos_oot_title_graph_patch(data, (size_t)got, why, sizeof why, old_nodes);
    if (!result) {
        const int stopped = at == ST_WAIT_GRAPH && move(ST_WAIT_GRAPH, ST_OFF);
        graphs_give();
        if (stopped) hos_log("skip title: %s; the title screen stays", why);
        return;
    }
    if (result == 1) {
        if (graph_count >= MAX_GRAPHS) {
            hos_oot_title_graph_unpatch(data, (size_t)got, old_nodes);
            graphs_give();
            return;
        }
        changed[graph_count].data = data;
        changed[graph_count].size = (size_t)got;
        changed[graph_count].old_nodes[0] = old_nodes[0];
        changed[graph_count].old_nodes[1] = old_nodes[1];
        graph_count++;
    }
    if (at == ST_WAIT_GRAPH) first = move(ST_WAIT_GRAPH, ST_GRAPH_CHANGED);
    graphs_give();
    if (first) hos_log("skip title: the title UI teardown now leads directly to the saved-game load");
}

static void restore_graphs(void) {
    int expected = 0;
    if (!__atomic_compare_exchange_n(&restored, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    graphs_take();
    const int count = graph_count;
    int undone = 0;
    for (int i = 0; i < count; i++)
        undone += hos_oot_title_graph_unpatch(changed[i].data, changed[i].size, changed[i].old_nodes);
    graphs_give();
    hos_log("skip title: gameplay settled; restored %d of %d title graph copies", undone, count);
}

void game_autoload_input(void) {
    if (!initialize()) return;
    const int64_t now = hos_now_ns() / 1000000;
    const int at = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
    if (at == ST_WAIT_GRAPH) {
        int stopped = 0;
        if (now - first_ms >= kGiveUpMs) {
            graphs_take();
            stopped = move(ST_WAIT_GRAPH, ST_OFF);
            graphs_give();
        }
        if (stopped)
            hos_log("skip title: the title graph was not read within %.0f seconds; the title screen stays", kGiveUpMs / 1000.0);
        return;
    }
    if (at == ST_GRAPH_CHANGED) {
        const int result = hos_oot_autoload_pick((unsigned)slot);
        int moved = 0;
        if (result > 0) {
            graphs_take();
            moved = move(ST_GRAPH_CHANGED, ST_SAVE_PICKED);
            graphs_give();
            if (moved)
                hos_log("skip title: slot_%02d selected; the game is loading it directly", slot);
        } else if (result < 0 || now - first_ms >= kGiveUpMs) {
            graphs_take();
            moved = move(ST_GRAPH_CHANGED, ST_FAILED);
            graphs_give();
            if (moved) {
                rx_option_set(HOS_OPT_SKIP_TITLE, 0);
                hos_log("skip title: the chosen save could not be loaded; turned the option off and restarting");
                hos_oot_autoload_restart();
            }
        }
        return;
    }
    if (at == ST_SAVE_PICKED && hos_oot_player_seen()) {
        graphs_take();
        const int current = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
        if (current == ST_SAVE_PICKED) {
            player_ms = now;
            __atomic_store_n(&state, ST_PLAYER_SEEN, __ATOMIC_RELEASE);
        }
        graphs_give();
        return;
    }
    /* Link's first update and the title sequence's final module work can overlap. Do not rewrite the live graph until
       gameplay has had time to settle; restoring on that first update races ModuleSystemWorker readers. */
    if (at == ST_PLAYER_SEEN && now - player_ms >= kRestoreDelayMs) {
        restore_graphs();
        __atomic_store_n(&state, ST_DONE, __ATOMIC_RELEASE);
    }
}
