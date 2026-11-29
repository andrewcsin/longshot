/* (longshot, Linux) The process sandbox (docs/dev/reference/sandbox.md): the game confines itself at its start: Landlock for files (read the
   game folder, write its own folders and files, nothing else of the home folder) and a seccomp filter that leaves it no network
   socket (Landlock has TCP from ABI 4 and nothing for UDP). What it needs the network or the desktop for goes through the
   broker (host/broker.c), started just before.

   From Landlock ABI 9 the builder applies Landlock and no_new_privs itself between its fork and the game's exec, and
   starts the broker outside them (builder/crates/build-core/src/sandbox_linux.rs, the same rules as sandbox_plan.h):
   the game then sees LONGSHOT_SANDBOX_BY_BUILDER, checks with the kernel that it is confined, and only adds its seccomp
   filter (builder_confined). Below ABI 9, the private folders need a namespace made before Landlock, so the game still
   confines itself as below.

   When: every run of the game, by default (host/sandbox_plan.h sbx_mode_of): HOS_SANDBOX=0 turns it off, strict refuses to
   start unconfined. HOS_SANDBOX comes from the real environment only: hos_main.c's env_line_allowed refuses it from
   longshot_env.txt. What it did decides whether a player's script mod may start (game/game.h game_set_confined: files and
   the network both confined).

   Below Landlock ABI 9 (no right for a pathname socket) it first hides the session bus and the user's other local services
   behind private folders: a user and mount namespace of its own whose /run, /tmp and $XDG_RUNTIME_DIR hold only what the
   rules name there (host/sandbox_private.h, host/sandbox_plan.h sbx_private_*). Where the system refuses that, a player's
   script mod is held, and the log and hos_sandbox_held_why say why and how to let it.

   hos_sandbox_start runs in main() before SDL, the sound or Vulkan start a thread: Landlock and seccomp bind the calling
   thread and the threads it starts after, so a thread already running would stay outside. On ABI 8 Landlock's TSYNC (and
   seccomp's own TSYNC on every kernel) covers every thread anyway. It never breaks a start: when Landlock is missing or a rule
   cannot be added, the run goes on with what could be applied, and the log says so (HOS_SANDBOX=strict stops instead). What it
   did is kept and logged once the log is open (hos_sandbox_log), as driver_env_choose's lines are.

   tests/test_sandbox_linux.py builds this file with HOS_SANDBOX_TEST: the system calls go to the test's stand-ins, which
   check the rules as the kernel would and record them. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "sandbox.h"
#ifdef __linux__
#include "hos_paths.h"   /* (hos_game_path_a: the game folder as everything else finds it; windows.h from host/posix) */
#include "sandbox_plan.h"
#include "sandbox_private.h"   /* (the private folders below ABI 9: sbxp_enter) */
#include "broker.h"
#include "dbus_proxy.h"   /* (dbp_address_of: the filter's socket as DBUS_SESSION_BUS_ADDRESS) */
#include "options_path.h"
#include "romfs_index.h"   /* (hos_romfs_index_nup_of: the player's .nup the RomFS is read from in place) */
#include "longshot_profile.h"   /* (LONGSHOT_PROFILE, LONGSHOT_DEV_MODS: the profile's list, trust file and mods) */
#include "../gpu/vk/compat/longshot_env.h"   /* (env_on: the switches' one rule, as the renderer reads LONGSHOT_PREPARE_ONLY) */
#ifndef HOS_SANDBOX_TEST
#include "hos_atomic_file.h"
#include "save_dir.h"   /* (the profile's saves/, chosen and made before the rules: hos_main.c main) */
#else
const char *hos_save_dir_chosen(void);   /* (host/save_dir.h's; the test's own stand-in) */   /* (the test's own: it has no Win32 layer) */
#define HOS_AF_NEW ".hosnew"
int hos_atomic_write(const char *path, const void *data, size_t size);
int hos_atomic_copy_file(const char *from, const char *to);
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SYS_landlock_create_ruleset
#define SYS_landlock_create_ruleset 444
#define SYS_landlock_add_rule 445
#define SYS_landlock_restrict_self 446
#endif
#ifndef SYS_seccomp
#if defined(__x86_64__)
#define SYS_seccomp 317
#elif defined(__aarch64__)
#define SYS_seccomp 277
#endif
#endif
#define LL_CREATE_RULESET_VERSION 1u
#define LL_RULE_PATH_BENEATH 1
#define SECCOMP_SET_MODE_FILTER_ 1u
#define SECCOMP_FILTER_FLAG_TSYNC_ 1u
/* (no Spectre v4 mitigation forced on the game's threads by the filter: older kernels' seccomp turned on SSBD for every
   filtered thread, a cost on every thread with nothing to protect here) */
#define SECCOMP_FILTER_FLAG_SPEC_ALLOW_ 4u
#if defined(__x86_64__)
#define SBX_ARCH_NATIVE SBX_ARCH_X86_64
#elif defined(__aarch64__)
#define SBX_ARCH_NATIVE SBX_ARCH_AARCH64
#else
#define SBX_ARCH_NATIVE 0u
#endif

#ifdef HOS_SANDBOX_TEST   /* (tests/test_sandbox_linux.py: the kernel's calls are the test's) */
long sbx_test_syscall(long nr, ...);
int sbx_test_prctl(int op, unsigned long arg);
int sbx_test_socket(int domain, int type, int protocol);
int sbx_test_open(const char *path, int flags);
void sbx_test_private(const char *const *hidden, int nh, const char *const *binds, int nb, SbxPrivate *out);
int sbx_test_tasks(void);
const char *sbx_test_proc(const char *path);   /* (/proc/self/mountinfo and /proc/sys's files: the test's own) */
#define SBX_SYSCALL sbx_test_syscall
#define SBX_PRCTL(op, arg) sbx_test_prctl(op, arg)
#define SBX_SOCKET sbx_test_socket
#define SBX_OPEN sbx_test_open
#define SBX_PRIVATE_ENTER sbx_test_private
#define SBX_TASKS sbx_test_tasks
#define SBX_PROCFILE(path) sbx_test_proc(path)
unsigned sbx_test_euid(void);
#define SBX_EUID sbx_test_euid
#else
#define SBX_SYSCALL syscall
#define SBX_PRCTL(op, arg) prctl(op, arg, 0, 0, 0)
#define SBX_SOCKET socket
#define SBX_OPEN open
#define SBX_PRIVATE_ENTER sbxp_enter
#define SBX_TASKS task_count
#define SBX_PROCFILE(path) (path)
#define SBX_EUID geteuid
#endif

void hos_language_txt_ensure(void);   /* (host/nn_applet.c) */
extern const char *hos_user_dir;      /* (host/nn_fs.c: the user folder, chosen by main before this: hos_main.c user_dir_early) */
#define LIST_MAX (1u << 20)           /* (a list's text at most: api::loader::list::LIST_MAX) */

struct ll_ruleset_attr { uint64_t handled_access_fs, handled_access_net, scoped; };
struct ll_path_beneath { uint64_t allowed_access; int32_t parent_fd; } __attribute__((packed));
struct sbx_fprog { unsigned short len; SbxBpf *filter; };

static char said[32 << 10];
static size_t said_n;
static int confined, network_closed, lets_scripts;
static SbxPrivate priv;          /* what became of the private folders (below ABI 9) */
static char held_why[2048];      /* why a player's script mod is held, "" when it is not: hos_sandbox_held_why */

static void say(const char *fmt, ...) {
    if (said_n >= sizeof said - 2) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(said + said_n, sizeof said - said_n - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    said_n += (size_t)n < sizeof said - said_n - 1 ? (size_t)n : sizeof said - said_n - 2;
    said[said_n++] = '\n';
    said[said_n] = 0;
}

int hos_sandbox_confined(void) { return confined; }
int hos_sandbox_network_closed(void) { return network_closed; }
int hos_sandbox_lets_scripts(void) { return lets_scripts; }
const char *hos_sandbox_held_why(void) { return lets_scripts ? "" : held_why; }
const char *hos_sandbox_note(void) {
    return lets_scripts ? "" : "Sandbox: not confined whole on this system, and a player's script mods are held (the log's "
                               "sandbox lines say why; HOS_SANDBOX=0 turns the sandbox off)";
}
#ifdef HOS_SANDBOX_TEST
const char *hos_sandbox_said(void) { return said; }
#endif

void hos_sandbox_log(void) {
    void hos_log(const char *fmt, ...);
    for (char *line = said; *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        if (*line) hos_log("%s", line);
        if (!end) break;
        *end = '\n';
        line = end + 1;
    }
}

/* ---- the folders, as the game will find them ---- */
static char pool[192][PATH_MAX];   /* (the paths found: a few dozen; a full pool leaves a path out, which only denies more) */
static int pooled;
static const char *keep(const char *fmt, ...) {
    if (pooled >= (int)(sizeof pool / sizeof *pool)) return NULL;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(pool[pooled], PATH_MAX, fmt, ap);
    va_end(ap);
    return n > 0 && n < PATH_MAX ? pool[pooled++] : NULL;
}
static const char *env(const char *name) {
    const char *v = getenv(name);
    return v && *v ? v : NULL;
}
static int is_dir(const char *p) {
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static int exists(const char *p) { return p && access(p, F_OK) == 0; }
/* p made whole against base (a folder; NULL: the working folder) */
static const char *whole(const char *p, const char *base) {
    if (!p || !*p) return NULL;
    if (p[0] == '/') return keep("%s", p);
    char cwd[PATH_MAX];
    if (!base) base = getcwd(cwd, sizeof cwd);
    return base ? keep("%s/%s", base, p) : NULL;
}
static const char *parent_of(const char *p) {
    if (!p) return NULL;
    const char *slash = strrchr(p, '/');
    if (!slash || slash == p) return NULL;
    return keep("%.*s", (int)(slash - p), p);
}
static void sync_dir(const char *p) {   /* (a folder's entries made to last; best effort) */
    const int fd = p ? open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
    if (fd >= 0) (void)fsync(fd), close(fd);
}
static void make_dirs(const char *p) {   /* (mkdir -p: a rule needs its folder to be there before the game makes it) */
    if (!p || p[0] != '/') return;
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s", p);
    for (char *q = path + 1;; q++) {
        if (*q != '/' && *q) continue;
        const char c = *q;
        *q = 0;
        mkdir(path, 0700);
        if (!c) break;
        *q = '/';
    }
}
static void add_to(const char **list, int cap, const char *p) {
    if (!p) return;
    for (int i = 0; i < cap; i++)
        if (!list[i]) {
            list[i] = p;
            return;
        }
}

/* ---- the files the game keeps its lists in ---- */
static char *read_small(const char *path, size_t cap, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *t = (char *)malloc(cap + 1);
    size_t n = t ? fread(t, 1, cap + 1, f) : 0;
    fclose(f);
    if (!t || n > cap) return free(t), NULL;
    t[n] = 0;
    if (len) *len = n;
    return t;
}
/* a part of the profile (LONGSHOT_PROFILE, as the game side's loader reads it: game/crates/api/src/loader): its
   profile.json, the list of mods the game writes; its trust.json, read alone; its mods/, the manual mods. NULL without a
   profile: no player's mods, no list and no trust file */
static const char *profile_part(const char *name) {
    char p[PATH_MAX];
    return longshot_profile_path(env(LONGSHOT_PROFILE), '/', name, p, sizeof p) ? whole(p, NULL) : NULL;
}
/* the player's .nup the RomFS is read from in place: named by the game files' index beside the image (host/romfs.c
   hos_romfs_index_beside; the game folder's when started with nothing), read from its header now, before the game opens it */
static const char *nup_of(const char *image, const char *game_dir) {
    const char *dir = image ? parent_of(whole(image, NULL)) : game_dir;
    const char *index = dir ? keep("%s/longshot_romfs.idx", dir) : NULL;
    if (index && !exists(index) && !image) index = keep("%s/data/longshot_romfs.idx", dir);   /* (an organized folder's, #2708) */
    char nup[PATH_MAX];
    return index && exists(index) && hos_romfs_index_nup_of(index, nup, sizeof nup) ? whole(nup, dir) : NULL;
}

/* The user folders, as hos_main.c's game_main chooses them: --user (made whole against the game folder when the game was
   started with nothing and image.bin is beside it, as options_path.c does); else, started with nothing, the folder main()
   chose before this (hos_main.c user_dir_early: saves_dir's, $XDG_DATA_HOME/longshot once the game folder's user/ moved
   there, or the user/ it kept, or where its link points), with the game folder's user/ among the game's own folders; else
   user/ in the working folder. The RomFS folder (--romfs, else the game folder's romfs/), the image and the .nup read */
static void user_folders(int argc, char **argv, const char *game_dir, SbxInput *in) {
    const char *user = NULL, *image = NULL, *romfs = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--romfs") && i + 1 < argc) romfs = argv[++i];
        else if ((!strcmp(argv[i], "--compile-shaders") || !strcmp(argv[i], "--mod-tests")) && i + 1 < argc) i++;
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) user = argv[++i];
        else if (!strcmp(argv[i], "--trace") || !strcmp(argv[i], "--prepare-shaders") || !strcmp(argv[i], "--mod-dev")) continue;
        else if (!image) image = argv[i];
    }
    char probe[PATH_MAX + 16];
    snprintf(probe, sizeof probe, "%s/image.bin", game_dir);
    char probe_data[PATH_MAX + 16];
    snprintf(probe_data, sizeof probe_data, "%s/data/image.bin", game_dir);   /* (an organized folder's, #2708) */
    const int beside = !image && (access(probe, F_OK) == 0 || access(probe_data, F_OK) == 0);
    int u = 0;
    if (user) {
        in->user_dirs[u++] = whole(user, beside ? game_dir : NULL);
    } else if (beside) {
        char real[PATH_MAX];
        const char *chosen = hos_user_dir && *hos_user_dir ? hos_user_dir : keep("%s/user", game_dir);
        if (chosen && realpath(chosen, real)) in->user_dirs[u++] = keep("%s", real);   /* (a link: where it points) */
        else if (chosen) in->user_dirs[u++] = whole(chosen, game_dir);
    } else {
        in->user_dirs[u++] = whole("user", NULL);
    }
    /* (each user folder and the game's folders in it made first: a rule names what is there; then the user folder and
       the one it is in synced, which the confined game cannot open to make their new entries last: host/nn_fs.c
       save_sync_outer) */
    for (int i = 0; i < u; i++) {
        for (int k = 0; k < SBX_USER_SUBDIRS; k++) make_dirs(keep("%s/%s", in->user_dirs[i], sbx_user_subdirs[k]));
        sync_dir(in->user_dirs[i]);
        char up[PATH_MAX];
        snprintf(up, sizeof up, "%s", in->user_dirs[i]);
        char *last = strrchr(up, '/');
        if (last && last != up) *last = 0, sync_dir(up);
    }
    /* (the profile's saves/, made by hos_save_dir_choose: synced as the user folder, and given the save tree's rights) */
    if ((in->save_dir = hos_save_dir_chosen())) {
        sync_dir(in->save_dir);
        char up[PATH_MAX];
        snprintf(up, sizeof up, "%s", in->save_dir);
        char *last = strrchr(up, '/');
        if (last && last != up) *last = 0, sync_dir(up);
    }
    add_to(in->read_only, SBX_LIST_MAX, whole(romfs ? romfs : (beside ? "romfs" : NULL), beside ? game_dir : NULL));
    add_to(in->read_only, SBX_LIST_MAX, whole(image, NULL));
    in->nup = nup_of(image, beside || !image ? game_dir : NULL);
}

/* A file the game writes at the top of a folder it may not write: made now when it is not there, as the game would make it
   (from its old place, carry, when that has what to carry; else empty_text), so its rule has a file to name. The game then
   writes it in place (host/hos_atomic_file.h does so where it cannot make the stand-in beside it) */
static void prepare_file(const char *path, const char *carry, int (*worth)(const char *text, size_t n), const char *empty_text) {
    if (!path || exists(path)) return;
    size_t n = 0;
    char *text = carry && strcmp(carry, path) ? read_small(carry, LIST_MAX, &n) : NULL;
    const int take = text && worth(text, n);
    free(text);
    if (take && hos_atomic_copy_file(carry, path)) return;
    hos_atomic_write(path, empty_text, strlen(empty_text));
}
/* (as host/options_path.c has_settings: a key=value line other than compile_shaders=, which stays the build's) */
static int has_settings(const char *text, size_t n) {
    (void)n;
    for (const char *line = text; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL) {
        const char *eq = strchr(line, '='), *end = strchr(line, '\n');
        if (eq && eq != line && (!end || eq < end) && strncmp(line, "compile_shaders=", 16)) return 1;
    }
    return 0;
}
/* a file and, when one was left, its stand-in, as files written in place */
static void writable_file(SbxInput *in, const char *path) {
    if (!path || !exists(path)) return;
    add_to(in->writable_files, SBX_LIST_MAX, path);
    const char *stand_in = keep("%s" HOS_AF_NEW, path);
    if (exists(stand_in)) add_to(in->writable_files, SBX_LIST_MAX, stand_in);
}

/* The folders of the libraries named by Vulkan JSON files (drivers' and layers': Steam's overlay, MangoHud, OBS, and the
   drivers VK_ICD_FILENAMES or VK_DRIVER_FILES name): read, so the loader can load them. An absolute library_path names its
   folder; a relative one with a '/' is beside the JSON file; a bare name is the system's search */
/* a JSON file's "library_path" value into lib (cap): 1 found */
static int json_library(const char *json_path, char *lib, size_t cap) {
    size_t n = 0;
    char *text = read_small(json_path, 64 << 10, &n);
    if (!text) return 0;
    const char *at = strstr(text, "\"library_path\"");
    const char *q = at ? strchr(at + 14, ':') : NULL;
    q = q ? strchr(q, '"') : NULL;
    if (q) snprintf(lib, cap, "%.*s", (int)strcspn(q + 1, "\""), q + 1);
    free(text);
    return q != NULL;
}
static void json_lib_dir(SbxInput *in, const char *json_path) {
    char lib[PATH_MAX];
    if (!json_library(json_path, lib, sizeof lib)) return;
    if (lib[0] == '/') add_to(in->lib_dirs, SBX_LIST_MAX, parent_of(keep("%s", lib)));
    else if (strchr(lib, '/')) add_to(in->lib_dirs, SBX_LIST_MAX, parent_of(keep("%s/%s", parent_of(json_path), lib)));
}
static void json_dir_libs(SbxInput *in, const char *dir) {
    DIR *d = dir ? opendir(dir) : NULL;
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        const size_t len = strlen(e->d_name);
        if (len > 5 && !strcmp(e->d_name + len - 5, ".json")) json_lib_dir(in, keep("%s/%s", dir, e->d_name));
    }
    closedir(d);
}
static void vulkan_libs(SbxInput *in) {
    static const char *const subs[] = {"implicit_layer.d", "explicit_layer.d", "icd.d"};
    for (int s = 0; s < 3; s++) {
        if (in->xdg_data_home) json_dir_libs(in, keep("%s/vulkan/%s", in->xdg_data_home, subs[s]));
        if (in->xdg_config_home) json_dir_libs(in, keep("%s/vulkan/%s", in->xdg_config_home, subs[s]));
    }
    static const char *const vars[] = {"VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LAYER_PATH",
                                       "VK_ADD_LAYER_PATH", "VK_IMPLICIT_LAYER_PATH", "VK_ADD_IMPLICIT_LAYER_PATH"};
    for (size_t v = 0; v < sizeof vars / sizeof *vars; v++)
        for (const char *list = env(vars[v]); list && *list;) {
            const size_t k = strcspn(list, ":");
            const char *one = k ? whole(keep("%.*s", (int)k, list), NULL) : NULL;
            if (is_dir(one)) json_dir_libs(in, one);
            else if (one) json_lib_dir(in, one), add_to(in->read_only, SBX_LIST_MAX, one);
            list += k + (list[k] != 0);
        }
    /* (and the folders of what LD_PRELOAD loads: the Steam overlay's gameoverlayrenderer.so reads beside itself) */
    for (const char *list = in->ld_preload; list && *list;) {
        const size_t k = strcspn(list, ": ");
        const char *dir = k ? parent_of(keep("%.*s", (int)k, list)) : NULL;
        if (dir && dir[0] == '/') add_to(in->lib_dirs, SBX_LIST_MAX, dir);
        list += k + (list[k] != 0);
    }
}

/* Steam's client libraries and runtime, read, when the game was started by Steam; its shader pre-caching folder written */
static void steam_dirs(SbxInput *in) {
    if (!env("SteamAppId") && !env("STEAM_COMPAT_CLIENT_INSTALL_PATH") && !env("SteamEnv")) return;
    in->steam = 1;
    say("sandbox: started by Steam: /dev/shm written, for its overlay (the Steam client's own shared memory is there too)");
    char real[PATH_MAX];
    const char *root = env("STEAM_COMPAT_CLIENT_INSTALL_PATH");
    if (!root && in->home && realpath(keep("%s/.steam/steam", in->home), real)) root = keep("%s", real);
    if (root) {
        static const char *const subs[] = {"linux64", "linux32", "ubuntu12_64", "ubuntu12_32", "steamrt64", "ubuntu12_32/steam-runtime"};
        for (size_t i = 0; i < sizeof subs / sizeof *subs; i++) add_to(in->read_only, SBX_LIST_MAX, keep("%s/%s", root, subs[i]));
    }
    const char *fossilize = env("STEAM_FOSSILIZE_DUMP_PATH");
    if (fossilize && fossilize[0] == '/') {
        const char *dir = is_dir(fossilize) ? fossilize : parent_of(fossilize);
        if (sbx_folder_narrow(dir, in->home)) add_to(in->writable, SBX_LIST_MAX, dir);
    }
}

/* The Headset row, read from the game's settings as the renderer reads it. */
static int headset_on(const char *options) {
    if (!options || env_on("LONGSHOT_PREPARE_ONLY")) return 0;
    char value[32];
    if (!game_options_has("headset")) return 0;
    game_options_value("headset", value, sizeof value);
    return atoi(value) != 0;
}
/* The active OpenXR runtime, when the Headset row is on, found as the OpenXR loader finds it on Linux (its
   manifest_file.cpp): XR_RUNTIME_JSON alone when set; else the first folder of $XDG_CONFIG_HOME, each of $XDG_CONFIG_DIRS
   (/etc/xdg) and /etc whose openxr/1 has active_runtime.<arch>.json (newer loaders) or active_runtime.json (every loader),
   both when both are there. A link is followed to its target, as the loader does before it makes a relative library_path
   whole against the manifest's folder. Its manifests read, its library's folder read and run (never the home, the root or
   a system folder), its socket (sbx_openxr_socket) when it is there. Nothing found: nothing given */
static void openxr_runtime(SbxInput *in) {
#if defined(__x86_64__)
    const char *const arch = "active_runtime.x86_64.json";
#elif defined(__aarch64__)
    const char *const arch = "active_runtime.aarch64.json";
#else
    const char *const arch = NULL;
#endif
    const char *found[2] = {NULL, NULL};
    if (env("XR_RUNTIME_JSON")) {
        found[0] = whole(env("XR_RUNTIME_JSON"), NULL);
    } else {
        const char *dirs[16] = {in->xdg_config_home};
        int nd = 1;
        char list[4096];
        snprintf(list, sizeof list, "%s", env("XDG_CONFIG_DIRS") ? env("XDG_CONFIG_DIRS") : "/etc/xdg");
        for (char *save = NULL, *d = strtok_r(list, ":", &save); d && nd < 15; d = strtok_r(NULL, ":", &save))
            if (d[0] == '/') dirs[nd++] = keep("%s", d);
        dirs[nd++] = "/etc";
        for (int i = 0; i < nd && !found[0] && !found[1]; i++) {
            if (!dirs[i]) continue;
            const char *a = arch ? keep("%s/openxr/1/%s", dirs[i], arch) : NULL, *p = keep("%s/openxr/1/active_runtime.json", dirs[i]);
            found[0] = exists(a) ? a : NULL;
            found[1] = exists(p) ? p : NULL;
        }
    }
    int any = 0;
    for (int i = 0; i < 2; i++) {
        char real[PATH_MAX], lib[PATH_MAX], lib_real[PATH_MAX];
        if (!found[i]) continue;
        if (!realpath(found[i], real)) {
            say("sandbox: Headset: the OpenXR runtime's manifest %s is not there: nothing given for it", found[i]);
            continue;
        }
        any = 1;
        struct stat st;   /* (a file with a library_path only: a folder named here must never be given whole) */
        if (stat(real, &st) || !S_ISREG(st.st_mode) || !json_library(real, lib, sizeof lib) || !lib[0]) {
            say("sandbox: Headset: %s is not an OpenXR runtime's manifest (no file with a library_path): nothing given", real);
            continue;
        }
        in->openxr_manifests[i] = keep("%s", real);
        const char *sock = sbx_openxr_socket(lib), *at = sock && in->xdg_runtime_dir ? keep("%s/%s", in->xdg_runtime_dir, sock) : NULL;
        if (at && exists(at)) in->openxr_sockets[i] = at;
        else if (at) say("sandbox: Headset: the OpenXR runtime's socket %s is not there (its service is not running): not given", at);
        if (!strchr(lib, '/')) continue;   /* (a bare name: the system's search, which the rules read already) */
        const char *named = lib[0] == '/' ? keep("%s", lib) : keep("%s/%s", parent_of(in->openxr_manifests[i]), lib);
        const char *dir = named && realpath(named, lib_real) ? parent_of(keep("%s", lib_real)) : NULL;
        if (sbx_folder_narrow(dir, in->home)) in->openxr_lib_dirs[i] = dir;
        else if (!dir) say("sandbox: Headset: the OpenXR runtime's library %s is not there: nothing given for it", named ? named : lib);
        else say("sandbox: Headset: the OpenXR runtime's library's folder %s is the home, the root or a system folder: not "
                 "given (a system folder is read already)", dir);
    }
    if (!any) say("sandbox: Headset: no active OpenXR runtime found (XR_RUNTIME_JSON, openxr/1/active_runtime.json): nothing given");
}

/* The folders diagnostic switches write to, when the real environment sets them (longshot_env.txt cannot: host/hos_main.c
   env_line_allowed): the folder a value names, or a file's folder, never the home, a folder above it or a system folder */
static void diagnostic_dirs(SbxInput *in) {
    static const char *const dirs[] = {"RX_VK_SHOTS", "HOS_PROFILE_DIR", "HOS_SHADER_DUMP", "RX_VK_DUMP", "RX_VK_HANG_DUMP"};
    static const char *const files[] = {"RX_VK_FRAME_LOG", "RX_VK_FRAMELOG", "HOS_SAMPLE_FILE", "HOS_SAMPLE_ALL", "HOS_AUDIO_DUMP",
                                        "HOS_CHAIN", "HOS_PRESENT_TRACE"};
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        const char *v = whole(env(dirs[i]), NULL);
        if (v) make_dirs(v);
        if (sbx_folder_narrow(v, in->home)) add_to(in->writable, SBX_LIST_MAX, v);
        else if (v) say("sandbox: %s=%s is not given: the home, the root or a system folder", dirs[i], v);
    }
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        const char *v = whole(env(files[i]), NULL), *dir = parent_of(v);
        if (sbx_folder_narrow(dir, in->home)) add_to(in->writable, SBX_LIST_MAX, dir);
        else if (v) say("sandbox: %s=%s is not written: its folder is the home, the root or a system folder (a folder of its own works)", files[i], v);
    }
}

/* The builder's mod store (LONGSHOT_MOD_STORE, <cache>/mods: docs/dev/reference/mod-store.md), read only: its blobs/ and
   versions/, a profile's mods from sources read through their records. Nothing else of the cache; the store is written by
   the builder alone */
static void mod_store_dirs(SbxInput *in) {
    const char *store = whole(env("LONGSHOT_MOD_STORE"), NULL);
    if (!store) return;
    static const char *const subs[] = {"blobs", "versions"};
    for (size_t i = 0; i < sizeof subs / sizeof *subs; i++) {
        const char *dir = keep("%s/%s", store, subs[i]);
        if (is_dir(dir) && sbx_folder_narrow(dir, in->home)) add_to(in->read_only, SBX_LIST_MAX, dir);
    }
}

/* The development mods' folders (LONGSHOT_DEV_MODS, joined by ':': longshot-builder mod run's, or the game's test mode's),
   read only: each a folder of its own, never the home, the root or a system folder. Their files are the author's, read
   where they are, so an edit reaches the game's hot reload */
static void dev_mod_dirs(SbxInput *in) {
    const char *list = env(LONGSHOT_DEV_MODS);
    if (!list) return;
    char buf[4096];
    if (snprintf(buf, sizeof buf, "%s", list) >= (int)sizeof buf) {
        say("sandbox: LONGSHOT_DEV_MODS is too long: its folders are not read");
        return;
    }
    for (char *save = NULL, *part = strtok_r(buf, ":", &save); part; part = strtok_r(NULL, ":", &save)) {
        const char *dir = whole(part, NULL);
        if (is_dir(dir) && sbx_folder_narrow(dir, in->home)) add_to(in->read_only, SBX_LIST_MAX, dir);
        else say("sandbox: LONGSHOT_DEV_MODS: %s is not read: not a folder, or the home, the root or a system folder", part);
    }
}

/* RX_VK_DLSS_DIR: read only when it is a folder of DLSS's runtime (a libnvidia-ngx-dlss.so in it), never a wider one */
static void dlss_dir(SbxInput *in) {
    const char *dir = whole(env("RX_VK_DLSS_DIR"), NULL);
    if (!dir) return;
    DIR *d = sbx_folder_narrow(dir, in->home) ? opendir(dir) : NULL;
    int found = 0;
    for (struct dirent *e; d && (e = readdir(d));) found |= !strncmp(e->d_name, "libnvidia-ngx-dlss", 18);
    if (d) closedir(d);
    if (found) add_to(in->read_only, SBX_LIST_MAX, dir);
    else say("sandbox: RX_VK_DLSS_DIR=%s is not read: no libnvidia-ngx-dlss.so in it, or a folder too wide to give", dir);
}

static void runtime_entries(SbxInput *in) {
    DIR *d = in->xdg_runtime_dir ? opendir(in->xdg_runtime_dir) : NULL;
    if (!d) return;
    static char names[64][256];
    int n = 0;
    for (struct dirent *e; (e = readdir(d)) && n < 63;) {
        const char *s = e->d_name;
        if (strncmp(s, "wayland-", 8) && strncmp(s, "gamescope-", 10) && strncmp(s, "pipewire-", 9) && strcmp(s, "pulse")) continue;
        snprintf(names[n], sizeof names[n], "%s", s);
        in->runtime_entries[n] = names[n];
        n++;
    }
    closedir(d);
}
/* the device files directly in /dev the game uses: NVIDIA's, hidraw (those there now; one plugged later is reached through
   /dev/input's evdev instead), udmabuf */
static void dev_nodes(SbxInput *in) {
    DIR *d = opendir("/dev");
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));)
        if ((!strncmp(e->d_name, "nvidia", 6) && strcmp(e->d_name, "nvidia-caps")) || !strncmp(e->d_name, "hidraw", 6) ||
            !strcmp(e->d_name, "udmabuf"))
            add_to(in->dev_nodes, SBX_LIST_MAX, keep("/dev/%s", e->d_name));
    closedir(d);
}

static int task_count(void) {
    DIR *d = opendir("/proc/self/task");
    int n = 0;
    if (!d) return -1;
    for (struct dirent *e; (e = readdir(d));) n += e->d_name[0] != '.';
    closedir(d);
    return n;
}
static void rights_text(uint64_t a, char *out) {
    char *p = out;
    if (a & SBX_FS_READ_FILE) *p++ = 'r';
    else if (a & SBX_FS_READ_DIR) *p++ = 'l';
    if (a & SBX_FS_WRITE_FILE) *p++ = 'w';
    if (a & SBX_FS_EXECUTE) *p++ = 'x';
    if (a & (SBX_FS_MAKE_REG | SBX_FS_MAKE_DIR)) *p++ = 'c';
    if (a & SBX_FS_IOCTL_DEV) *p++ = 'i';
    if (a & SBX_FS_MAKE_SOCK) *p++ = 'S';
    if (a & SBX_FS_RESOLVE_UNIX) *p++ = 's';
    *p = 0;
}

/* Landlock: 1 applied, 0 not (said why). A rule refused for its socket right alone (RESOLVE_UNIX, which a kernel may not take
   on a file) loses that right and is kept, or skipped when it had nothing else: one socket the game cannot reach is better
   than no Landlock. Any other refused rule drops the whole Landlock part, as a partial set would deny what it should allow */
static int apply_landlock(const SbxAbiPlan *plan, const SbxInput *in, int threads) {
    static SbxRule rules[256];
    int dropped = 0;
    const int n = sbx_rules_build(in, plan->fs, rules, (int)(sizeof rules / sizeof *rules), &dropped);
    if (dropped) {
        say("sandbox: %d rules did not fit or had too long a path: files and folders are not confined", dropped);
        return 0;
    }
    struct ll_ruleset_attr attr = {plan->fs, plan->net, plan->scoped};
    const int rs = (int)SBX_SYSCALL(SYS_landlock_create_ruleset, &attr, sizeof attr, 0u);
    if (rs < 0) {
        say("sandbox: Landlock refused the ruleset (%s): files and folders are not confined", strerror(errno));
        return 0;
    }
    int added = 0, missing = 0, skipped = 0;
    for (int i = 0; i < n; i++) {
        const int fd = open(rules[i].path, O_PATH | O_CLOEXEC);
        if (fd < 0) {
            missing++;
            continue;
        }
        struct stat st;
        uint64_t access = rules[i].access;
        if (fstat(fd, &st) == 0 && !S_ISDIR(st.st_mode)) access &= SBX_FS_FILE_RIGHTS;
        if (!access) {
            close(fd);
            continue;
        }
        struct ll_path_beneath pb = {access, fd};
        int r = (int)SBX_SYSCALL(SYS_landlock_add_rule, rs, LL_RULE_PATH_BENEATH, &pb, 0u);
        int err = errno;
        if (r && (access & SBX_FS_RESOLVE_UNIX)) {
            pb.allowed_access = access & ~SBX_FS_RESOLVE_UNIX;
            r = pb.allowed_access ? (int)SBX_SYSCALL(SYS_landlock_add_rule, rs, LL_RULE_PATH_BENEATH, &pb, 0u) : 0;
            say("sandbox: the socket right for %s was refused (%s): that socket is not reachable%s", rules[i].path, strerror(err),
                pb.allowed_access ? "" : "; the rule is skipped");
            if (!r && !pb.allowed_access) {
                skipped++;
                close(fd);
                continue;
            }
            access = pb.allowed_access, err = errno;
        }
        close(fd);
        if (r) {
            say("sandbox: Landlock refused the rule for %s (%s): files and folders are not confined", rules[i].path, strerror(err));
            close(rs);
            return 0;
        }
        char text[12];
        rights_text(access, text);
        say("sandbox: allowed %-5s %s (%s)", text, rules[i].path, rules[i].why);
        added++;
    }
    if (SBX_PRCTL(PR_SET_NO_NEW_PRIVS, 1)) {
        say("sandbox: no_new_privs refused (%s): not confined", strerror(errno));
        close(rs);
        return 0;
    }
    int r = (int)SBX_SYSCALL(SYS_landlock_restrict_self, rs, plan->restrict_flags);
    const int tsync = !r && plan->restrict_flags;
    if (r && plan->restrict_flags) {   /* (TSYNC refused: this thread, and what it starts) */
        say("sandbox: Landlock's TSYNC was refused (%s): this thread alone", strerror(errno));
        r = (int)SBX_SYSCALL(SYS_landlock_restrict_self, rs, 0u);
    }
    const int err = errno;
    close(rs);
    if (r) {
        say("sandbox: Landlock could not restrict the process (%s): files and folders are not confined", strerror(err));
        return 0;
    }
    say("sandbox: files and folders confined by Landlock ABI %d: %d rules (%d paths not there, %d skipped)%s", plan->abi, added,
        missing, skipped, tsync ? ", on every thread at once (TSYNC)" : "");
    if (threads > 1 && !tsync)
        say("sandbox: %d threads were already running and stay outside Landlock (no TSYNC before ABI 8)", threads - 1);
    return 1;
}

/* why a player's script mod is held, into held_why and the log: files or the network not confined, else the private
   folders not in place below ABI 9 (sbx_lets_scripts, sbx_private_why) */
static void say_scripts_held(int fs, int net, int abi) {
    if (!fs || !net)
        snprintf(held_why, sizeof held_why, "a player's script mod is held (the game plays without it): it runs only with files "
                 "and the network both confined, and %s (the log's sandbox lines say why)",
                 !fs && !net ? "neither is" : !fs ? "files are not" : "the network is not");
    else sbx_private_why(&priv, abi, held_why, sizeof held_why);
    say("sandbox: %s", held_why);
}

static int read_sysctl(const char *name, long *v) {   /* (a /proc/sys file's number) */
    char path[128], text[32];
    snprintf(path, sizeof path, "/proc/sys/%s", name);
    FILE *f = fopen(SBX_PROCFILE(path), "r");
    if (!f) return 0;
    const int ok = fgets(text, sizeof text, f) != NULL;
    fclose(f);
    char *end;
    *v = ok ? strtol(text, &end, 10) : 0;
    return ok && end != text;
}
/* whether every hidden folder there has the private folders' tmpfs on top (a restart: the run before made them) */
static int private_already(const char *const *hidden, int nh) {
    size_t n = 0;
    char *text = read_small(SBX_PROCFILE("/proc/self/mountinfo"), 4u << 20, &n);
    if (!text) return 0;
    int all = 1, any = 0;
    for (int h = 0; h < nh; h++)
        if (is_dir(hidden[h])) any = 1, all &= sbx_mountinfo_private(text, hidden[h]);
    free(text);
    return any && all;
}

/* The private folders (below Landlock ABI 9): the session bus and the user's other local services hidden by a user and
   mount namespace of the game's own, before Landlock and seccomp (host/sandbox_private.h). bus: DBUS_SESSION_BUS_ADDRESS
   as the session set it. may_make 0: a restart already confined, which can only find what the run before made. Into priv */
static void private_folders(int abi, const SbxInput *in, const char *bus, int may_make) {
    memset(&priv, 0, sizeof priv);
    long v;
    priv.apparmor_restrict = read_sysctl("kernel/apparmor_restrict_unprivileged_userns", &v) ? (int)v : -1;
    priv.userns_clone = read_sysctl("kernel/unprivileged_userns_clone", &v) ? (int)v : -1;
    priv.max_userns = read_sysctl("user/max_user_namespaces", &v) ? v : -1;
    priv.flatpak = exists("/.flatpak-info");
    static char exe[PATH_MAX];
    const ssize_t e = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[e > 0 ? e : 0] = 0;
    priv.exe = exe;
    if (abi < 1 || abi >= SBX_ABI_SCRIPTS) {
        priv.status = SBX_PRIVATE_NOT_NEEDED;
        return;
    }
    const char *hidden[SBX_HIDDEN_MAX];
    const int nh = sbx_hidden_dirs(in ? in->xdg_runtime_dir : env("XDG_RUNTIME_DIR"), hidden);
    if (private_already(hidden, nh)) {   /* (a restart: the namespace came through execve, its capabilities did not) */
        priv.status = SBX_PRIVATE_OK;
        say("sandbox: the private folders are those the run before this restart made");
        return;
    }
    if (!may_make) {
        priv.status = SBX_PRIVATE_RESTART;
        return;
    }
    const int reach = sbx_bus_reach(bus, hidden, nh);
    if (reach == SBX_BUS_ELSEWHERE || (reach == SBX_BUS_ABSTRACT && abi < 6)) {
        priv.status = reach == SBX_BUS_ELSEWHERE ? SBX_PRIVATE_BUS_ELSEWHERE : SBX_PRIVATE_BUS_ABSTRACT;
        return;
    }
    if (SBX_EUID() == 0) {
        priv.status = SBX_PRIVATE_ROOT;
        return;
    }
    const int threads = SBX_TASKS();
    if (threads != 1) {
        priv.status = SBX_PRIVATE_THREADS, priv.threads = threads;
        return;
    }
    /* what to bind back: every path the rules name (with every right, the sockets' too, whatever this ABI handles), where
       each leads when it is a link from outside them (/dev/log to /run/systemd/journal's socket), and the working folder:
       those in a hidden folder */
    static SbxRule all[256];
    static char real[256][PATH_MAX];
    static const char *paths[2 * 256 + 1], *binds[192];
    int dropped = 0, cut = 0, np = 0;
    const int n = sbx_rules_build(in, ~0ull, all, (int)(sizeof all / sizeof *all), &dropped);
    for (int i = 0; i < n; i++) {
        paths[np++] = all[i].path;
        if (realpath(all[i].path, real[i]) && strcmp(real[i], all[i].path)) paths[np++] = real[i];
    }
    char cwd[PATH_MAX];
    paths[np++] = getcwd(cwd, sizeof cwd);
    const int nb = sbx_private_binds(paths, np, hidden, nh, binds, (int)(sizeof binds / sizeof *binds), &cut);
    if (dropped || cut) {
        priv.status = SBX_PRIVATE_PLAN;
        return;
    }
    SBX_PRIVATE_ENTER(hidden, nh, binds, nb, &priv);
    if (priv.status != SBX_PRIVATE_OK) return;
    char list[256] = "";
    for (int h = 0; h < nh; h++) snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", h ? ", " : "", hidden[h]);
    say("sandbox: the private folders: %s hidden (a user and mount namespace of the game's own), %d paths bound back into "
        "them; the session bus and the user's other local services there are out of reach", list, nb);
    for (int i = 0; i < nb; i++) say("sandbox: bound back %s", binds[i]);
}

static int apply_seccomp(int threads) {
#if defined(TRACY_ENABLE)
    (void)threads;
    say("sandbox: the network stays open: a LONGSHOT_TRACY build talks to the profiler over TCP");
    return 0;
#else
    SbxBpf prog[64];
    const int n = SBX_ARCH_NATIVE ? sbx_seccomp_build(SBX_ARCH_NATIVE, prog, 64) : 0;
#ifdef SYS_seccomp
    if (n) {
        struct sbx_fprog f = {(unsigned short)n, prog};
        SBX_PRCTL(PR_SET_NO_NEW_PRIVS, 1);
        unsigned spec = SECCOMP_FILTER_FLAG_SPEC_ALLOW_;
        long r = SBX_SYSCALL(SYS_seccomp, SECCOMP_SET_MODE_FILTER_, SECCOMP_FILTER_FLAG_TSYNC_ | spec, &f);
        if (r < 0 && errno == EINVAL) { /* (a kernel before 4.17 knows no SPEC_ALLOW) */
            spec = 0;
            r = SBX_SYSCALL(SYS_seccomp, SECCOMP_SET_MODE_FILTER_, SECCOMP_FILTER_FLAG_TSYNC_, &f);
        }
        int every = 1;
        if (r != 0) {
            /* (TSYNC refused: a positive answer is a thread it could not sync, -1 the filter itself. With no other thread the
               calling one is all there is) */
            say("sandbox: seccomp's TSYNC was refused (%s): %s", r > 0 ? "a thread could not take it" : strerror(errno),
                threads <= 1 ? "this thread alone, the only one" : "the threads already running stay outside");
            r = SBX_SYSCALL(SYS_seccomp, SECCOMP_SET_MODE_FILTER_, spec, &f);
            every = 0;
        }
        if (r == 0) {
            char allowed[128] = "", refused[256] = "";
            for (int i = 0; i < SBX_FAMILIES; i++) {
                char *to = sbx_families[i].allowed ? allowed : refused;
                const size_t cap = sbx_families[i].allowed ? sizeof allowed : sizeof refused;
                snprintf(to + strlen(to), cap - strlen(to), "%s%s", *to ? ", " : "", sbx_families[i].name);
            }
            say("sandbox: the network closed (seccomp, %s): sockets %s only; %s and every other family refused, and io_uring; "
                "no namespaces (clone and unshare's flags, setns, clone3), userfaultfd, keyrings, perf_event_open or bpf",
                every ? "every thread" : "this thread and those it starts", allowed, refused);
            return 1;
        }
        say("sandbox: the seccomp filter was refused (%s): the network stays open", strerror(errno));
        return 0;
    }
#endif
    (void)threads;
    say("sandbox: no seccomp filter for this architecture: the network stays open");
    return 0;
#endif
}

/* (a restart that adopted the broker of the run before it) whether this process is confined whole already, as the kernel
   says, never as the adoption says (audit N1: the broker is handed down by a run whether or not it was confined): a network
   socket is refused (seccomp's filter), and the trust file, which the player may write and the rules give read alone, is
   refused for writing (Landlock: access() is not Landlock's to answer, open() is). 1 yes; 0 with why */
static int confined_already(const char *trust, const char **why) {
    const int s = SBX_SOCKET(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s >= 0) return close(s), *why = "a network socket opens", 0;
    if (!trust || !*trust || access(trust, W_OK)) return *why = "no trust file its user may write, to look at Landlock with", 0;
    const int fd = SBX_OPEN(trust, O_WRONLY | O_CLOEXEC);
    if (fd >= 0) return close(fd), *why = "the trust file opens for writing", 0;
    if (errno != EACCES) return *why = "the trust file could not be opened to look at Landlock with", 0;
    return 1;
}

/* Whether this process is under a Landlock domain already, as the kernel says: the root folder, which no rule of the plan
   lists, is refused (EACCES). The builder's word (LONGSHOT_SANDBOX_BY_BUILDER) is never taken alone */
static int confined_by_builder(void) {
    const int fd = SBX_OPEN("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) return close(fd), 0;
    return errno == EACCES;
}

/* The builder applied Landlock and no_new_privs (from ABI 9 only, where no private folder is needed: below it the game
   still confines itself) and started the broker outside them (LONGSHOT_BROKER_FD, LONGSHOT_BUS_DIR). Left here: the
   broker adopted, the session bus through its filter, and the seccomp filter, which a restart has already (a network
   socket refused) */
static int builder_confined(int mode, int abi, const char *game) {
    static char trust[PATH_MAX + 16];
    const char *trust_at = profile_part("trust.json");
    snprintf(trust, sizeof trust, "%s", trust_at ? trust_at : "");
    hos_broker_trust_file(trust);
    const int broker = getenv("LONGSHOT_BROKER_FD") ? hos_broker_launch(game) : 0;
    say(broker ? "sandbox: files and folders confined by the builder (Landlock ABI %d); the broker it started runs"
               : "sandbox: files and folders confined by the builder (Landlock ABI %d); no broker: no mods' network or local "
                 "IPC or links from inside the sandbox",
        abi);
    static char bus[256], bus_address[1024];
    if (broker && hos_broker_dbus_proxy(bus, sizeof bus) == 1 && dbp_address_of(bus, bus_address, sizeof bus_address)) {
        setenv("DBUS_SESSION_BUS_ADDRESS", bus_address, 1);
        say("sandbox: the session bus through the broker's filter (%s): the screensaver's inhibit and gamemode's calls only", bus);
    }
    const int s = SBX_SOCKET(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s >= 0) close(s);
    const int net = s < 0 ? 1 : apply_seccomp(task_count());
    if (s < 0) say("sandbox: the network closed already (the run before this restart)");
    confined = 1, network_closed = net, lets_scripts = sbx_lets_scripts(1, net, abi, 0);
    if (mode == SBX_MODE_STRICT && !net) {
        fprintf(stderr, "%s", said);
        fprintf(stderr, "sandbox: HOS_SANDBOX=strict and the game could not be confined whole: it does not start\n");
        return -1;
    }
    const SbxAbiPlan p = sbx_abi_plan(abi);
    for (int i = 0; sbx_abi_open(&p, i); i++) say("sandbox: stays open on this kernel: %s", sbx_abi_open(&p, i));
    say("sandbox: %s (HOS_SANDBOX=0 turns it off, for debugging; docs/dev/reference/sandbox.md)",
        net ? "confined" : "files confined, the network open");
    if (!lets_scripts) say_scripts_held(1, net, abi);
    return 0;
}

// doc: docs/dev/reference/sandbox.md#what-is-confined
int hos_sandbox_start(int argc, char **argv) {
    const char *value = getenv("HOS_SANDBOX");
    const int mode = sbx_mode_of(value);
    char game[PATH_MAX], exe[PATH_MAX];
    DWORD g = hos_game_path_a(game, sizeof game);
    while (g && game[g - 1] != '/') g--;
    if (g > 1) game[g - 1] = 0;
    else snprintf(game, sizeof game, ".");
    const ssize_t e = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[e > 0 ? e : 0] = 0;
    char *slash = strrchr(exe, '/');
    if (slash && slash != exe) *slash = 0;

    if (!sbx_should_confine(mode)) {
        say("sandbox: off (HOS_SANDBOX=%s): the game runs with everything its user can do, and so do a player's script mods",
            value);
        return 0;
    }
    const int abi_raw = (int)SBX_SYSCALL(SYS_landlock_create_ruleset, NULL, (size_t)0, LL_CREATE_RULESET_VERSION);
    const int abi_err = errno;   /* (ENOSYS: not built in; EOPNOTSUPP: built in, turned off at boot) */
    const SbxAbiPlan plan = sbx_abi_plan(abi_raw > 0 ? abi_raw : 0);
    const int threads = task_count();
    if (mode == SBX_MODE_STRICT && plan.abi < 1) {
        fprintf(stderr, "sandbox: HOS_SANDBOX=strict and this kernel has no Landlock (%s): the game does not start unconfined\n",
                abi_raw < 0 ? strerror(abi_err) : "ABI 0");
        return -1;
    }
    say("sandbox: confining the game (%s)", sbx_mode_name(mode));
    /* (the builder confined it already, between its fork and the exec: build_core::sandbox_linux. The game keeps only
       the seccomp step, and adopts the broker the builder started outside its Landlock) */
    const char *by = getenv("LONGSHOT_SANDBOX_BY_BUILDER");
    if (by && *by) {
        if (confined_by_builder()) return builder_confined(mode, plan.abi, game);
        say("sandbox: the builder said it confined the game, but the kernel lets it list /: it confines itself");
    }

    /* the folders the broker and the rules name, made first (Landlock names what is there; the broker's roots too) */
    const int organized = access(keep("%s/data/image.bin", game), F_OK) == 0;   /* (#2708's layout: sbx_game_subdir) */
    for (int i = 0; i < SBX_GAME_SUBDIRS; i++)
        if (strcmp(sbx_game_subdirs[i], "user")) make_dirs(keep("%s/%s", game, sbx_game_subdir(sbx_game_subdirs[i], organized)));

    /* the broker before the sandbox: it must be outside what it serves. A restart's (the broker handed down, which a run
       does whether or not it was confined) is kept, and this process is taken as confined only when the kernel says the
       run before confined it whole: the domain and the filter came through execve, and applying them again would only
       stack another layer (Landlock allows 16). Else this run confines itself as any start does, its broker kept */
    /* (the profile's trust file: the broker keeps the player's yes there, and the game only reads it) */
    static char trust[PATH_MAX + 16];
    const char *trust_at = profile_part("trust.json");
    snprintf(trust, sizeof trust, "%s", trust_at ? trust_at : "");
    hos_broker_trust_file(trust);
    const int broker = hos_broker_launch(game);
    if (broker && hos_broker_adopted()) {
        const char *why = "";
        if (confined_already(trust, &why)) {
            confined = network_closed = 1;
            private_folders(plan.abi, NULL, NULL, 0);   /* (the same kernel: the run before had this ABI) */
            lets_scripts = sbx_lets_scripts(1, 1, plan.abi, priv.status == SBX_PRIVATE_OK);
            say("sandbox: confined by the run before this restart (the kernel refuses the network and a write of the trust "
                "file; its broker goes on serving this one)");
            if (!lets_scripts) say_scripts_held(1, 1, plan.abi);
            return 0;
        }
        say("sandbox: the run before this restart did not confine this process whole (%s): it confines itself, the "
            "broker of the run before kept", why);
    }
    say(broker ? "sandbox: the broker runs (mods' network and local IPC, links and folders opened go through it)"
               : "sandbox: the broker could not be started: no mods' network or local IPC or links from inside the sandbox");

    SbxInput in;
    memset(&in, 0, sizeof in);
    in.home = env("HOME");
    in.xdg_cache_home = env("XDG_CACHE_HOME") ? env("XDG_CACHE_HOME") : (in.home ? keep("%s/.cache", in.home) : NULL);
    in.xdg_data_home = env("XDG_DATA_HOME") ? env("XDG_DATA_HOME") : (in.home ? keep("%s/.local/share", in.home) : NULL);
    in.xdg_config_home = env("XDG_CONFIG_HOME") ? env("XDG_CONFIG_HOME") : (in.home ? keep("%s/.config", in.home) : NULL);
    in.xdg_runtime_dir = env("XDG_RUNTIME_DIR");
    in.game_dir = game;
    in.organized = organized;
    in.exe_dir = exe[0] ? exe : NULL;
    user_folders(argc, argv, game, &in);
    /* the session bus through the broker's filter (host/broker_dbus.c): the libraries that look for the bus (SDL's
       screensaver inhibit, gamemode) find the filter's socket, the one socket of a bus the rules give (set before any thread:
       setenv is not safe with others running) */
    static char bus[256], bus_address[1024], bus_before[1024];
    snprintf(bus_before, sizeof bus_before, "%s", env("DBUS_SESSION_BUS_ADDRESS") ? env("DBUS_SESSION_BUS_ADDRESS") : "");
    if (broker && hos_broker_dbus_proxy(bus, sizeof bus) == 1 && dbp_address_of(bus, bus_address, sizeof bus_address)) {
        setenv("DBUS_SESSION_BUS_ADDRESS", bus_address, 1);
        in.dbus_proxy = bus;
        say("sandbox: the session bus through the broker's filter (%s): the screensaver's inhibit and gamemode's calls only", bus);
    } else if (broker) {
        say("sandbox: no session bus through the broker (none to filter, or the filter could not start)");
    }
    if (in.xdg_data_home && is_dir(keep("%s/longshot", in.xdg_data_home))) make_dirs(keep("%s/longshot/nfc", in.xdg_data_home));

    /* the files the game writes at the top of folders it may not write: the settings without a profile (host/options_path.c), the profile's profile.json (the loader's list, game/crates/api/src/loader), the mods' items journal (the user folder's,
       game/crates/api/src/services/items.rs), language.txt, mouse_sens.txt. Each written in place where no stand-in can be
       made beside it (host/hos_atomic_file.h), so each is made now when it is not there: a rule names a file that is */
    const char *options = hos_options_file()[0] ? hos_options_file() : NULL;
    /* (settings.toml made empty: the game reads an empty one as none, and an older Longshot's file beside it into it, settings_file.rs
       OLD_FILES; never copied over, the old file's lines are not TOML) */
    prepare_file(options, NULL, has_settings, "");
    /* (the settings' own folder, a profile's settings/ or the game folder's without one (host/longshot_profile.h,
       host/options_path.c), written whole: the file beside itself then moved over, which takes the folder. Never the file
       alone: a write in place could leave it cut short) */
    static char settings_dir[4096];
    if (longshot_settings_folder_of(options, settings_dir, sizeof settings_dir) && is_dir(settings_dir))
        add_to(in.writable, SBX_LIST_MAX, settings_dir);
    else if (options)
        say("sandbox: the settings file %s has no folder of its own: nothing saved this run", options);
    const char *mods_list = profile_part("profile.json");
    const char *items = in.user_dirs[0] ? keep("%s/longshot_mod_items.txt", in.user_dirs[0]) : NULL;
    prepare_file(mods_list, NULL, NULL, "{\n  \"mods\": []\n}\n");
    prepare_file(items, NULL, NULL, "");
    writable_file(&in, mods_list);
    writable_file(&in, items);
    /* (the profile's trust.json, read and never written: the unsafe tier's grants and the code the player accepted, which only the
       launcher or an unconfined game writes (the broker keeps a grant taken back alone), so a game taken over cannot grant
       itself the unsafe tier for the next start. Made first, so a restart can tell from it whether Landlock holds) */
    if (trust[0]) prepare_file(trust, NULL, NULL, "{\n  \"mods\": []\n}\n");
    if (trust[0] && exists(trust)) add_to(in.read_only, SBX_LIST_MAX, keep("%s", trust));
    hos_language_txt_ensure();
    writable_file(&in, keep("%s/%s", game, organized ? "config/language.txt" : "language.txt"));
    for (int i = 0; i < 4 && in.user_dirs[i]; i++) writable_file(&in, keep("%s/mouse_sens.txt", in.user_dirs[i]));

    add_to(in.read_only, SBX_LIST_MAX, whole(env("HOS_ENV_FILE"), NULL));
    add_to(in.read_only, SBX_LIST_MAX, profile_part("mods"));   /* (the profile's manual mods) */
    add_to(in.read_only, SBX_LIST_MAX, whole(env("SDL_GAMECONTROLLERCONFIG_FILE"), NULL));
    add_to(in.writable, SBX_LIST_MAX, whole(env("LONGSHOT_NFC_DIR"), NULL));
    in.control_dir = parent_of(whole(env("HOS_CONTROL"), NULL));
    dlss_dir(&in);
    mod_store_dirs(&in);
    dev_mod_dirs(&in);
    /* (development: the built-in script mods read from their sources, game/crates/api/src/system.rs; a narrow folder only) */
    {
        const char *sys = whole(env("HOS_SYSTEM_MODS_DIR"), NULL);
        if (sys && is_dir(sys) && sbx_folder_narrow(sys, in.home)) add_to(in.read_only, SBX_LIST_MAX, sys);
        else if (sys) say("sandbox: HOS_SYSTEM_MODS_DIR=%s is not read: not a folder, or the home, the root or a system folder", sys);
    }
    diagnostic_dirs(&in);
    /* a private /tmp of the game's own, as TMPDIR (set before any thread: setenv is not safe with others running) */
    char tmp[64];
    snprintf(tmp, sizeof tmp, "/tmp/longshot-%ld", (long)getuid());
    if ((mkdir(tmp, 0700) == 0 || errno == EEXIST) && is_dir(tmp)) {
        struct stat st;
        if (lstat(tmp, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid()) {
            add_to(in.writable, SBX_LIST_MAX, keep("%s", tmp));
            setenv("TMPDIR", tmp, 1);
        }
    }
    in.mesa_cache_dir = env("MESA_SHADER_CACHE_DIR") ? env("MESA_SHADER_CACHE_DIR") : env("MESA_GLSL_CACHE_DIR");
    in.nv_cache_dir = env("__GL_SHADER_DISK_CACHE_PATH");
    in.nvidia = access("/dev/nvidiactl", F_OK) == 0;
    /* (the drivers' shader caches of the game's own, $XDG_CACHE_HOME/longshot/mesa and nvidia, are named by the builder
       before it starts the game (build_core::driver_caches), unless the player or Steam named one: whichever the
       variables name is granted below) */
    /* (the renderer's shader store, as gpu/vk/spirv_pack.h default_dir finds it: LONGSHOT_SHADER_STORE (0: none), else
       $XDG_CACHE_HOME/longshot/shaders, else ~/.cache/longshot/shaders; made first, a folder the switch names only when it
       is narrow) */
    const char *store = env("LONGSHOT_SHADER_STORE");
    if (store && !strcmp(store, "0")) store = NULL;
    else if (store) store = whole(store, NULL);
    else if (env("XDG_CACHE_HOME") && env("XDG_CACHE_HOME")[0] == '/') store = keep("%s/longshot/shaders", env("XDG_CACHE_HOME"));
    else if (in.home) store = keep("%s/.cache/longshot/shaders", in.home);
    if (store && sbx_folder_narrow(store, in.home)) make_dirs(store), in.shader_store = store;
    else if (store) say("sandbox: LONGSHOT_SHADER_STORE=%s is not written: the home, the root or a system folder", store);
    static char vk[8192];
    static const char *const vk_vars[] = {"VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LAYER_PATH",
                                          "VK_ADD_LAYER_PATH", "VK_IMPLICIT_LAYER_PATH", "VK_ADD_IMPLICIT_LAYER_PATH"};
    vk[0] = 0;
    for (size_t i = 0; i < sizeof vk_vars / sizeof *vk_vars; i++)
        if (env(vk_vars[i]) && strlen(vk) + strlen(env(vk_vars[i])) + 2 < sizeof vk)
            strcat(vk, *vk ? ":" : ""), strcat(vk, env(vk_vars[i]));
    in.vk_paths = vk;
    in.ld_library_path = env("LD_LIBRARY_PATH");
    in.ld_preload = env("LD_PRELOAD");
    in.xauthority = env("XAUTHORITY");
    in.wayland_display = env("WAYLAND_DISPLAY");
    in.pipewire_remote = env("PIPEWIRE_REMOTE");
    in.pulse_server = env("PULSE_SERVER");
    vulkan_libs(&in);
    if (headset_on(options)) openxr_runtime(&in);   /* (the row off: not a rule more) */
    steam_dirs(&in);
    runtime_entries(&in);
    dev_nodes(&in);

    /* (below ABI 9: the private folders, before Landlock and seccomp, which refuses any namespace after) */
    private_folders(plan.abi, &in, bus_before, 1);
    const int hidden = priv.status == SBX_PRIVATE_OK;
    if (hidden && !in.dbus_proxy && env("DBUS_SESSION_BUS_ADDRESS")) {   /* (it names a socket hidden now: no bus at all) */
        unsetenv("DBUS_SESSION_BUS_ADDRESS");
        say("sandbox: no session bus (DBUS_SESSION_BUS_ADDRESS unset): the broker has no filter of it, and the real one is hidden");
    }
    const SbxAbiPlan confine = sbx_abi_plan_for(plan.abi, hidden);
    char x11[64];
    if ((confine.scoped & SBX_SCOPE_ABSTRACT_UNIX) && sbx_x11_path_display(env("DISPLAY"), x11, sizeof x11) &&
        access(x11, F_OK) == 0) {   /* (before any X connection: the window and the Vulkan driver come after) */
        setenv("DISPLAY", x11, 1);
        say("sandbox: DISPLAY=%s (X11's abstract socket is out of reach)", x11);
    }
    const int fs = confine.abi >= 1 ? apply_landlock(&confine, &in, threads) : 0;
    if (plan.abi < 1) say("sandbox: no Landlock in this kernel (%s): files and folders are not confined", abi_raw < 0 ? strerror(abi_err) : "ABI 0");
    const int net = apply_seccomp(threads);
    confined = fs, network_closed = net, lets_scripts = sbx_lets_scripts(fs, net, plan.abi, hidden);
    if (mode == SBX_MODE_STRICT && (!fs || !net)) {
        fprintf(stderr, "%s", said);
        fprintf(stderr, "sandbox: HOS_SANDBOX=strict and the game could not be confined whole: it does not start\n");
        return -1;
    }
    for (int i = 0; sbx_abi_open(&confine, i); i++) say("sandbox: stays open on this kernel: %s", sbx_abi_open(&confine, i));
    say("sandbox: %s (HOS_SANDBOX=0 turns it off, for debugging; docs/dev/reference/sandbox.md)",
        fs && net ? "confined" : fs ? "files confined, the network open" : net ? "the network closed, files open" : "not confined");
    if (!lets_scripts) say_scripts_held(fs, net, plan.abi);   /* (host/hos_main.c hos_sandbox_lets_scripts) */
    return 0;
}
#else
typedef int sandbox_linux_unused;   /* (Windows: host/sandbox_windows.c) */
#endif
