/* (longshot, Linux) The process sandbox (docs/dev/reference/sandbox.md): the game confines itself at its start, for every player, modded or
   not (spec 12.2): Landlock for files (read the game folder, write the user folder and the caches, nothing else of the home
   folder), and a seccomp filter that leaves it no network socket (Landlock has TCP from ABI 4 and nothing for UDP). What it
   needs the network or the desktop for goes through the broker (host/broker.c), started just before.

   hos_sandbox_start runs in main() before SDL, the sound or Vulkan start a thread: Landlock and seccomp bind the calling
   thread and the threads it starts after, so a thread already running would stay outside. On ABI 8 Landlock's TSYNC (and
   seccomp's own TSYNC on every kernel) covers every thread anyway. It never breaks a start: when Landlock is missing or a
   rule cannot be added, the run goes on with what could be applied, and the log says so (HOS_SANDBOX=strict stops instead).
   What it did is kept and logged once the log is open (hos_sandbox_log), as driver_env_choose's lines are. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "sandbox.h"
#ifdef __linux__
#include "hos_paths.h"   /* (hos_game_path_a: the game folder as everything else finds it; windows.h from host/posix) */
#include "sandbox_plan.h"
#include "broker.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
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
#if defined(__x86_64__)
#define SBX_ARCH_NATIVE SBX_ARCH_X86_64
#elif defined(__aarch64__)
#define SBX_ARCH_NATIVE SBX_ARCH_AARCH64
#else
#define SBX_ARCH_NATIVE 0u
#endif

struct ll_ruleset_attr { uint64_t handled_access_fs, handled_access_net, scoped; };
struct ll_path_beneath { uint64_t allowed_access; int32_t parent_fd; } __attribute__((packed));
struct sbx_fprog { unsigned short len; SbxBpf *filter; };

static char said[24 << 10];
static size_t said_n;
static int confined, network_closed;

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

/* The user folders, as hos_main.c's game_main and options_path.c choose them (without saves_dir's move, which runs later
   inside the sandbox): --user (made whole against the game folder when the game was started with nothing and image.bin is
   beside it, as options_path.c does); else, started with nothing, $XDG_DATA_HOME/longshot (or where the game folder's user/
   link points) and the game folder's user/; else user/ in the working folder */
static void user_folders(int argc, char **argv, const char *game_dir, SbxInput *in) {
    const char *user = NULL, *image = NULL, *romfs = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--romfs") && i + 1 < argc) romfs = argv[++i];
        else if (!strcmp(argv[i], "--compile-shaders") && i + 1 < argc) i++;
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) user = argv[++i];
        else if (!strcmp(argv[i], "--trace") || !strcmp(argv[i], "--prepare-shaders")) continue;
        else if (!image) image = argv[i];
    }
    char probe[PATH_MAX + 16];
    snprintf(probe, sizeof probe, "%s/image.bin", game_dir);
    const int beside = !image && access(probe, F_OK) == 0;
    int u = 0, ro = 0;
    if (user) {
        in->user_dirs[u++] = whole(user, beside ? game_dir : NULL);
    } else if (beside) {
        const char *link = keep("%s/user", game_dir);
        struct stat st;
        if (link && lstat(link, &st) == 0 && S_ISLNK(st.st_mode)) {
            char real[PATH_MAX];
            if (realpath(link, real)) in->user_dirs[u++] = keep("%s", real);
        } else {
            const char *data = in->xdg_data_home;
            if (data) in->user_dirs[u++] = keep("%s/longshot", data);
        }
    } else {
        in->user_dirs[u++] = whole("user", NULL);
    }
    for (int i = 0; i < u; i++) make_dirs(in->user_dirs[i]);
    const char *options = env("HOS_OPTIONS_FILE");
    if (options) in->options_dir = parent_of(whole(options, NULL));
    in->options_beside_game = !options && !user;
    in->read_only[ro++] = whole(romfs ? romfs : (beside ? "romfs" : NULL), beside ? game_dir : NULL);
    in->read_only[ro++] = whole(image, NULL);
    in->read_only[ro++] = whole(env("HOS_ENV_FILE"), NULL);
    in->read_only[ro++] = whole(env("HOS_MODS"), NULL);
    in->read_only[ro++] = whole(env("RX_VK_DLSS_DIR"), NULL);
    in->read_only[ro++] = whole(env("SDL_GAMECONTROLLERCONFIG_FILE"), NULL);
    in->writable[0] = whole(env("LONGSHOT_NFC_DIR"), NULL);
    in->control_dir = parent_of(whole(env("HOS_CONTROL"), NULL));
}

/* the folders of the Vulkan layers' libraries named by absolute path in their JSON files (the Steam overlay's, MangoHud's,
   OBS's): read, so the loader can load them */
static void layer_dirs(SbxInput *in) {
    const char *dirs[16];
    int nd = 0;
    static const char *const subs[] = {"implicit_layer.d", "explicit_layer.d"};
    for (int s = 0; s < 2; s++) {
        if (in->xdg_data_home) dirs[nd++] = keep("%s/vulkan/%s", in->xdg_data_home, subs[s]);
        if (in->xdg_config_home) dirs[nd++] = keep("%s/vulkan/%s", in->xdg_config_home, subs[s]);
    }
    static const char *const vars[] = {"VK_LAYER_PATH", "VK_ADD_LAYER_PATH", "VK_IMPLICIT_LAYER_PATH", "VK_ADD_IMPLICIT_LAYER_PATH"};
    for (size_t v = 0; v < sizeof vars / sizeof *vars && nd < 15; v++) {
        const char *list = env(vars[v]);
        for (; list && *list && nd < 15;) {
            const size_t k = strcspn(list, ":");
            if (k) dirs[nd++] = keep("%.*s", (int)k, list);
            list += k + (list[k] != 0);
        }
    }
    int nl = 0;
    for (int i = 0; i < nd && nl < SBX_LIST_MAX; i++) {
        DIR *d = dirs[i] ? opendir(dirs[i]) : NULL;
        if (!d) continue;
        for (struct dirent *e; (e = readdir(d)) && nl < SBX_LIST_MAX;) {
            const size_t len = strlen(e->d_name);
            if (len < 6 || strcmp(e->d_name + len - 5, ".json")) continue;
            char path[PATH_MAX], text[64 << 10];
            snprintf(path, sizeof path, "%s/%s", dirs[i], e->d_name);
            FILE *f = fopen(path, "rb");
            if (!f) continue;
            const size_t n = fread(text, 1, sizeof text - 1, f);
            fclose(f);
            text[n] = 0;
            const char *at = strstr(text, "\"library_path\"");
            const char *q = at ? strchr(at + 14, ':') : NULL;
            q = q ? strchr(q, '"') : NULL;
            if (!q || q[1] != '/') continue;
            const size_t len2 = strcspn(q + 1, "\"");
            char lib[PATH_MAX];
            snprintf(lib, sizeof lib, "%.*s", (int)len2, q + 1);
            const char *dir = parent_of(keep("%s", lib));
            if (dir) in->layer_lib_dirs[nl++] = dir;
        }
        closedir(d);
    }
    /* (and the folders of what LD_PRELOAD loads: the Steam overlay's gameoverlayrenderer.so reads beside itself) */
    for (const char *list = in->ld_preload; list && *list && nl < SBX_LIST_MAX;) {
        const size_t k = strcspn(list, ": ");
        const char *dir = k ? parent_of(keep("%.*s", (int)k, list)) : NULL;
        if (dir && dir[0] == '/') in->layer_lib_dirs[nl++] = dir;
        list += k + (list[k] != 0);
    }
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
    if (a & SBX_FS_WRITE_FILE) *p++ = 'w';
    if (a & SBX_FS_EXECUTE) *p++ = 'x';
    if (a & (SBX_FS_MAKE_REG | SBX_FS_MAKE_DIR)) *p++ = 'c';
    if (a & SBX_FS_IOCTL_DEV) *p++ = 'i';
    if (a & SBX_FS_MAKE_SOCK) *p++ = 'S';
    if (a & SBX_FS_RESOLVE_UNIX) *p++ = 's';
    *p = 0;
}

/* Landlock: 1 applied, 0 not (said why) */
static int apply_landlock(const SbxAbiPlan *plan, const SbxInput *in, int threads) {
    static SbxRule rules[160];
    int dropped = 0;
    const int n = sbx_rules_build(in, plan->fs, rules, (int)(sizeof rules / sizeof *rules), &dropped);
    if (dropped) {
        say("sandbox: %d rules did not fit or had too long a path: files and folders are not confined", dropped);
        return 0;
    }
    struct ll_ruleset_attr attr = {plan->fs, plan->net, plan->scoped};
    const int rs = (int)syscall(SYS_landlock_create_ruleset, &attr, sizeof attr, 0u);
    if (rs < 0) {
        say("sandbox: Landlock refused the ruleset (%s): files and folders are not confined", strerror(errno));
        return 0;
    }
    int added = 0, missing = 0;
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
        const int r = (int)syscall(SYS_landlock_add_rule, rs, LL_RULE_PATH_BENEATH, &pb, 0u);
        const int err = errno;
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
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) {
        say("sandbox: no_new_privs refused (%s): not confined", strerror(errno));
        close(rs);
        return 0;
    }
    int r = (int)syscall(SYS_landlock_restrict_self, rs, plan->restrict_flags);
    if (r && plan->restrict_flags) r = (int)syscall(SYS_landlock_restrict_self, rs, 0u);   /* (TSYNC refused: this thread) */
    const int err = errno;
    close(rs);
    if (r) {
        say("sandbox: Landlock could not restrict the process (%s): files and folders are not confined", strerror(err));
        return 0;
    }
    say("sandbox: files and folders confined by Landlock ABI %d: %d rules (%d paths not there)%s", plan->abi, added, missing,
        plan->restrict_flags ? ", on every thread at once (TSYNC)" : "");
    if (threads > 1 && !plan->restrict_flags)
        say("sandbox: %d threads were already running and stay outside Landlock (no TSYNC before ABI 8)", threads - 1);
    return 1;
}

static int apply_seccomp(void) {
#if defined(TRACY_ENABLE)
    say("sandbox: the network stays open: a LONGSHOT_TRACY build talks to the profiler over TCP");
    return 0;
#else
    SbxBpf prog[32];
    const int n = SBX_ARCH_NATIVE ? sbx_seccomp_build(SBX_ARCH_NATIVE, prog, 32) : 0;
#ifdef SYS_seccomp
    if (n) {
        struct sbx_fprog f = {(unsigned short)n, prog};
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
        if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER_, SECCOMP_FILTER_FLAG_TSYNC_, &f) == 0) {
            char allowed[128] = "", refused[256] = "";
            for (int i = 0; i < SBX_FAMILIES; i++) {
                char *to = sbx_families[i].allowed ? allowed : refused;
                const size_t cap = sbx_families[i].allowed ? sizeof allowed : sizeof refused;
                snprintf(to + strlen(to), cap - strlen(to), "%s%s", *to ? ", " : "", sbx_families[i].name);
            }
            say("sandbox: the network closed (seccomp, every thread): sockets %s only; %s and every other family refused, and "
                "io_uring", allowed, refused);
            return 1;
        }
        say("sandbox: the seccomp filter was refused (%s): the network stays open", strerror(errno));
        return 0;
    }
#endif
    say("sandbox: no seccomp filter for this architecture: the network stays open");
    return 0;
#endif
}

// doc: docs/dev/reference/architecture.md#the-process-sandbox
int hos_sandbox_start(int argc, char **argv) {
    const char *value = getenv("HOS_SANDBOX");
    const int mode = sbx_mode_of(value);
    if (mode == SBX_MODE_OFF) {
        say("sandbox: off (HOS_SANDBOX=%s): the game runs with everything its user can do", value);
        return 0;
    }
    char game[PATH_MAX], exe[PATH_MAX];
    DWORD g = hos_game_path_a(game, sizeof game);
    while (g && game[g - 1] != '/') g--;
    if (g > 1) game[g - 1] = 0;
    else snprintf(game, sizeof game, ".");
    const ssize_t e = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[e > 0 ? e : 0] = 0;
    char *slash = strrchr(exe, '/');
    if (slash && slash != exe) *slash = 0;

    const int abi_raw = (int)syscall(SYS_landlock_create_ruleset, NULL, 0, LL_CREATE_RULESET_VERSION);
    const int abi_err = errno;   /* (ENOSYS: not built in; EOPNOTSUPP: built in, turned off at boot) */
    const SbxAbiPlan plan = sbx_abi_plan(abi_raw > 0 ? abi_raw : 0);
    const int threads = task_count();
    if (mode == SBX_MODE_STRICT && plan.abi < 1) {
        fprintf(stderr, "sandbox: HOS_SANDBOX=strict and this kernel has no Landlock (%s): the game does not start unconfined\n",
                abi_raw < 0 ? strerror(abi_err) : "ABI 0");
        return -1;
    }
    /* the broker first: it must be outside the sandbox it serves */
    const int broker = hos_broker_launch(game);
    say(broker ? "sandbox: the broker runs (Discord's socket, crash reports, links and folders opened go through it)"
               : "sandbox: the broker could not be started: no Discord status, crash reports or links from inside the sandbox");

    SbxInput in;
    memset(&in, 0, sizeof in);
    in.home = env("HOME");
    in.xdg_cache_home = env("XDG_CACHE_HOME") ? env("XDG_CACHE_HOME") : (in.home ? keep("%s/.cache", in.home) : NULL);
    in.xdg_data_home = env("XDG_DATA_HOME") ? env("XDG_DATA_HOME") : (in.home ? keep("%s/.local/share", in.home) : NULL);
    in.xdg_config_home = env("XDG_CONFIG_HOME") ? env("XDG_CONFIG_HOME") : (in.home ? keep("%s/.config", in.home) : NULL);
    in.xdg_runtime_dir = env("XDG_RUNTIME_DIR");
    in.game_dir = game;
    in.exe_dir = exe[0] ? exe : NULL;
    user_folders(argc, argv, game, &in);
    /* the game folder's folders it writes: made now, so their rules have a folder to name (cache/ and logs/ are already,
       host/game_layout.c; bug-reports/ the crash record makes at every start; modcache/ only where there are mods) */
    make_dirs(keep("%s/bug-reports", game));
    if (is_dir(keep("%s/mods", game)) || env("HOS_MODS")) make_dirs(keep("%s/modcache", game));
    in.mesa_cache_dir = env("MESA_SHADER_CACHE_DIR") ? env("MESA_SHADER_CACHE_DIR") : env("MESA_GLSL_CACHE_DIR");
    in.nv_cache_dir = env("__GL_SHADER_DISK_CACHE_PATH");
    in.nvidia = access("/dev/nvidiactl", F_OK) == 0;
    if (!in.mesa_cache_dir && in.xdg_cache_home && is_dir(in.xdg_cache_home)) {
        make_dirs(keep("%s/mesa_shader_cache", in.xdg_cache_home));
        make_dirs(keep("%s/mesa_shader_cache_db", in.xdg_cache_home));
    }
    if (!in.nv_cache_dir && in.nvidia && in.xdg_cache_home && is_dir(in.xdg_cache_home)) make_dirs(keep("%s/nvidia", in.xdg_cache_home));
    static char vk[8192];
    static const char *const vk_vars[] = {"VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LAYER_PATH",
                                          "VK_ADD_LAYER_PATH", "VK_IMPLICIT_LAYER_PATH", "VK_ADD_IMPLICIT_LAYER_PATH"};
    for (size_t i = 0; i < sizeof vk_vars / sizeof *vk_vars; i++)
        if (env(vk_vars[i]) && strlen(vk) + strlen(env(vk_vars[i])) + 2 < sizeof vk)
            strcat(vk, *vk ? ":" : ""), strcat(vk, env(vk_vars[i]));
    in.vk_paths = vk;
    in.ld_library_path = env("LD_LIBRARY_PATH");
    in.ld_preload = env("LD_PRELOAD");
    in.xauthority = env("XAUTHORITY");
    in.wayland_display = env("WAYLAND_DISPLAY");
    in.pipewire_remote = env("PIPEWIRE_REMOTE");
    layer_dirs(&in);
    runtime_entries(&in);

    const int fs = plan.abi >= 1 ? apply_landlock(&plan, &in, threads) : 0;
    if (plan.abi < 1) say("sandbox: no Landlock in this kernel (%s): files and folders are not confined", abi_raw < 0 ? strerror(abi_err) : "ABI 0");
    const int net = apply_seccomp();
    confined = fs, network_closed = net;
    if (mode == SBX_MODE_STRICT && (!fs || !net)) {
        fprintf(stderr, "%s", said);
        fprintf(stderr, "sandbox: HOS_SANDBOX=strict and the game could not be confined whole: it does not start\n");
        return -1;
    }
    for (int i = 0; sbx_abi_open(&plan, i); i++) say("sandbox: stays open on this kernel: %s", sbx_abi_open(&plan, i));
    say("sandbox: %s (HOS_SANDBOX=0 turns it off, for debugging; docs/dev/reference/sandbox.md)",
        fs && net ? "confined" : fs ? "files confined, the network open" : net ? "the network closed, files open" : "not confined");
    return 0;
}
#else
typedef int sandbox_linux_unused;   /* (Windows: host/sandbox_windows.c) */
#endif
