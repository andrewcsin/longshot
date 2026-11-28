/* (longshot) The network broker (broker.h, docs/dev/reference/sandbox.md#the-broker): a process of its own that the game starts before it
   confines itself (host/sandbox_linux.c), the same executable started as `longshot-game-process --broker <fd> <game folder>`, which main()
   hands here first thing so it starts nothing of the game. It holds what the confined game may not: the network (a performance summary, sent with the system's curl), and the desktop (xdg-open for a link or a folder). It answers
   over SOCK_SEQPACKET channels (broker_frame.h): the game's, given at its start, and its side channel, asked for at the first
   send. It ends when every channel it serves has closed: after the game is gone. It is not confined itself yet (a Landlock of
   its own is for later); what it does is limited by what it takes:
   - opening: https links under the crash_issue= address and Longshot's pages; folders and .txt/.json/.log files
     under the game folder's logs/ and bug-reports/; at most one a second;
   - mods' network and local IPC (spec 9.4, host/broker_net.c): a channel of its own for the game, one at a time, which the
     engine serves on a thread of the broker's with every check it makes in-process (grants, the address rule and its
     pinning, the endpoints the build's own mods declare, limits); libcurl is loaded at the first WebSocket or fetch. A
     build without the engine (no host/broker_net.h yet) answers BROKER_E_NONE;
   - the trust file: a confined game's change of it kept only when it narrows it (a grant taken back), by the game side's
     reader (game/game.h game_trust_record), in the file the game named before it was confined;
   - the session bus: a socket of the broker's (host/broker_dbus.c) that lets the screensaver's inhibit and gamemode's calls
     through to the real bus, and nothing else;
   - a performance summary: to the perf_reports= address of the game folder's longshot_version.txt, read here before the game
     was confined (never an address a client names), https only, no redirect, a plain file of at most 1 MiB, 64 a run, one at
     a time;
   - a file saved in the player's Downloads folder (the Insert menu's Save my pipeline list): a name of Longshot's only, never
     over a link, its folder opened after. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "broker.h"
/* (mods' network: bnet_use_broker for the game, broker_net_serve for the broker; the engine's files come with mods' network,
   game/DESIGN.md "The together step's network and IPC": until they are in the tree the broker serves no net channel) */
#if defined(__has_include)
#if __has_include("broker_net.h")
#include "broker_net.h"
#define BROKER_HAS_NET 1
#endif
#endif
#ifndef BROKER_HAS_NET
#define BROKER_HAS_NET 0
#endif

#ifdef __linux__
#include "broker_dbus.h"   /* (the session bus's filter) */
#include "broker_grants.h"   /* (where the mods' own mod.json are: each network grant is held to its mod's) */
#include "broker_trust.h"    /* (the profile's trust.json: a grant the confined game takes back, kept by the broker) */
#include "../game/game.h"    /* (game_trust_record: the trust file's change checked and written by the game side's reader) */
#include "broker_frame.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define CHANNELS_MAX 8
#define CURL_OUT_MAX (64u << 10)
#define BUF_CAP (BROKER_HEADER + BROKER_PAYLOAD_MAX + 1)

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* =============================== the client's side: the game ======================================================= */
static int chan = -1;
static pthread_mutex_t chan_lock = PTHREAD_MUTEX_INITIALIZER;

static int adopted;   /* (the broker of the run before a restart: this process is confined already) */

int hos_broker_running(void) { return __atomic_load_n(&chan, __ATOMIC_ACQUIRE) >= 0; }
int hos_broker_adopted(void) { return adopted; }

/* a channel lost (a reply that did not come in time leaves it out of step): closed, and every later call on it says no
   broker (the game's: no broker at all; the side channel: another is asked for) */
static void chan_drop_in(int *cp) {
    const int c = *cp;
    __atomic_store_n(cp, -1, __ATOMIC_RELEASE);
    if (c >= 0) close(c);
}
static void chan_drop(void) { chan_drop_in(&chan); }
/* One request and its reply on the channel *cp (its lock held for both): the reply's result (BROKER_OK...), its data after
   the result in out (*out_n bytes), its fd in *got_fd (-1 none); -1 no broker or no answer */
static int request_in(int *cp, pthread_mutex_t *lk, uint16_t type, const void *payload, size_t n, int send_fd, void *out,
                      size_t out_cap, size_t *out_n, int *got_fd, int timeout_ms) {
    if (out_n) *out_n = 0;
    if (got_fd) *got_fd = -1;
    pthread_mutex_lock(lk);
    int r = -1;
    const int c = *cp;
    if (c >= 0 && broker_send(c, type, payload, n, send_fd)) {
        uint8_t *buf = (uint8_t *)malloc(BUF_CAP);
        const int64_t until = now_ms() + timeout_ms;
        for (;;) {
            const int64_t left = until - now_ms();
            struct pollfd p = {c, POLLIN, 0};
            if (!buf || left <= 0 || (poll(&p, 1, (int)left) < 0 && errno != EINTR)) {
                chan_drop_in(cp);
                break;
            }
            if (!(p.revents & (POLLIN | POLLHUP | POLLERR))) continue;
            BrokerFrame f;
            int fd = -1;
            const int got = broker_recv(c, buf, BUF_CAP, 1, &f, &fd);
            if (got == 2) continue;
            if (got != BROKER_PARSE_OK || f.type != (type | BROKER_REPLY) || f.length < 4) {
                if (fd >= 0) close(fd);
                chan_drop_in(cp);
                break;
            }
            r = (int)broker_le32(f.payload);
            const size_t data = f.length - 4;
            if (out && out_n) {
                const size_t k = data < out_cap ? data : out_cap;
                memcpy(out, f.payload + 4, k);
                *out_n = k;
            }
            if (got_fd) *got_fd = fd;
            else if (fd >= 0) close(fd);
            break;
        }
        free(buf);
    } else if (c >= 0) {
        chan_drop_in(cp);
    }
    pthread_mutex_unlock(lk);
    return r;
}
static int request(uint16_t type, const void *payload, size_t n, int send_fd, void *out, size_t out_cap, size_t *out_n,
                   int *got_fd, int timeout_ms) {
    return request_in(&chan, &chan_lock, type, payload, n, send_fd, out, out_cap, out_n, got_fd, timeout_ms);
}
/* The side channel: a second channel of the game's, asked for at its first use, for the requests that wait for the network
   (a performance summary's send), so the game's own channel is never held while they do */
static int side = -1;
static pthread_mutex_t side_lock = PTHREAD_MUTEX_INITIALIZER, side_make = PTHREAD_MUTEX_INITIALIZER;
static int new_channel(void) {
    int fd = -1;
    if (request(BROKER_CHANNEL, NULL, 0, -1, NULL, 0, NULL, &fd, 2000) != BROKER_OK) {
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
}
static int side_request(uint16_t type, const void *payload, size_t n, int send_fd, void *out, size_t out_cap, size_t *out_n,
                        int timeout_ms) {
    pthread_mutex_lock(&side_make);
    if (__atomic_load_n(&side, __ATOMIC_ACQUIRE) < 0) __atomic_store_n(&side, new_channel(), __ATOMIC_RELEASE);
    pthread_mutex_unlock(&side_make);
    return request_in(&side, &side_lock, type, payload, n, send_fd, out, out_cap, out_n, NULL, timeout_ms);
}

static int is_channel(int fd) {
    struct stat st;
    int type = 0;
    socklen_t len = sizeof type;
    return fd >= 0 && fstat(fd, &st) == 0 && S_ISSOCK(st.st_mode) && getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) == 0 &&
           type == SOCK_SEQPACKET;
}
/* LONGSHOT_BROKER_FD: a channel handed down, taken (not passed on to this process's own children) */
static int take_env_channel(void) {
    const char *e = getenv("LONGSHOT_BROKER_FD");
    if (!e || !*e) return -1;
    char *end = NULL;
    const long fd = strtol(e, &end, 10);
    unsetenv("LONGSHOT_BROKER_FD");
    if (!end || *end || fd < 3 || fd > 65535 || !is_channel((int)fd)) return -1;
    fcntl((int)fd, F_SETFD, FD_CLOEXEC);
    return (int)fd;
}

/* (the game, before the broker starts) the trust file the broker keeps the player's yes in: passed to the broker at its
   start, so a confined game cannot name another file */
static char trust_file[PATH_MAX];
void hos_broker_trust_file(const char *path) { snprintf(trust_file, sizeof trust_file, "%s", path ? path : ""); }

// doc: docs/dev/reference/sandbox.md#the-broker
int hos_broker_launch(const char *game_dir) {
    /* (a run the sandbox set out to confine: mods' network is the broker's or none, whether the broker starts or not) */
#if BROKER_HAS_NET
    bnet_use_broker(hos_broker_running, hos_broker_net_channel);
#endif
    if (hos_broker_running()) return 1;
    int fd = take_env_channel();   /* (a restart: the broker of the run before goes on serving this one) */
    if (fd >= 0) {
        __atomic_store_n(&chan, fd, __ATOMIC_RELEASE);
        uint8_t v[4], back[8];
        size_t n = 0;
        broker_put32(v, BROKER_VERSION);
        if (request(BROKER_HELLO, v, 4, -1, back, sizeof back, &n, NULL, 2000) == BROKER_OK) return adopted = 1, 1;
        chan_drop();   /* (gone, or another version: a new one is started; it is confined if this run already is) */
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) return 0;
    int child = sv[1];
    if (child <= 3) {   /* (dup2 onto itself would keep its close-on-exec: moved out of the way first) */
        child = fcntl(sv[1], F_DUPFD_CLOEXEC, 10);
        close(sv[1]);
        if (child < 0) return close(sv[0]), 0;
    }
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", game_dir && *game_dir ? game_dir : ".");
    char *argv[] = {(char *)"longshot-broker", (char *)"--broker", (char *)"3", dir, trust_file, NULL};
    /* (without LD_PRELOAD: an overlay's library has no business in the process that holds the network) */
    size_t ne = 0, ke = 0;
    while (environ && environ[ne]) ne++;
    char **env = (char **)malloc((ne + 1) * sizeof *env);
    if (!env) return close(child), close(sv[0]), 0;
    for (size_t i = 0; i < ne; i++)
        if (strncmp(environ[i], "LD_PRELOAD=", 11)) env[ke++] = environ[i];
    env[ke] = NULL;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, child, 3);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    pid_t pid;
    const int err = posix_spawn(&pid, "/proc/self/exe", &fa, NULL, argv, env);
    posix_spawn_file_actions_destroy(&fa);
    free(env);
    close(child);
    if (err) return close(sv[0]), 0;
    __atomic_store_n(&chan, sv[0], __ATOMIC_RELEASE);
    uint8_t v[4], back[8];
    size_t n = 0;
    broker_put32(v, BROKER_VERSION);
    if (request(BROKER_HELLO, v, 4, -1, back, sizeof back, &n, NULL, 3000) != BROKER_OK || n < 4 || broker_le32(back) != BROKER_VERSION) {
        chan_drop();
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return 0;
    }
    return 1;
}

char **hos_broker_exec_env(char **envp) {
    const int c = __atomic_load_n(&chan, __ATOMIC_ACQUIRE);
    if (c < 0 || !envp) return envp;
    size_t n = 0;
    while (envp[n]) n++;
    char **out = (char **)malloc((n + 2) * sizeof *out);
    static char own[48];
    if (!out) return envp;
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (strncmp(envp[i], "LONGSHOT_BROKER_FD=", 19)) out[k++] = envp[i];
    snprintf(own, sizeof own, "LONGSHOT_BROKER_FD=%d", c);
    out[k++] = own;
    out[k] = NULL;
    fcntl(c, F_SETFD, 0);   /* (kept across execve: the new run adopts it) */
    return out;
}

int hos_broker_open(const char *what) {
    if (!hos_broker_running()) return -1;
    const size_t n = what ? strlen(what) : 0;
    if (!n || n > BROKER_URL_MAX) return 0;
    return request(BROKER_OPEN, what, n, -1, NULL, 0, NULL, NULL, 5000) == BROKER_OK;
}

int hos_broker_perf_send(const char *path) {
    if (!hos_broker_running()) return -1;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    uint8_t out[8];
    size_t n = 0;
    const int r = side_request(BROKER_PERF_SEND, NULL, 0, fd, out, sizeof out, &n, 15000);
    close(fd);
    if (r < 0 && !hos_broker_running()) return -1;
    return r == BROKER_OK && n >= 4 ? (int)broker_le32(out) : 0;
}

int hos_broker_save_download(const char *name, const void *data, size_t size, int show, char *dir, size_t cap, int *where) {
    if (dir && cap) dir[0] = 0;
    if (where) *where = 0;
    if (!hos_broker_running()) return -1;
    const size_t k = name ? strlen(name) : 0;
    if (!k || k > BROKER_DOWNLOAD_NAME_MAX || size > BROKER_DOWNLOAD_MAX) return 0;
    /* (the file's bytes beside the request: a memory file of the game's, which the broker copies; nothing on the disk the
       game could not write) */
    const int fd = memfd_create("longshot-download", MFD_CLOEXEC);
    if (fd < 0) return 0;
    const uint8_t *p = (const uint8_t *)data;
    for (size_t at = 0; at < size;) {
        const ssize_t w = write(fd, p + at, size - at);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return close(fd), 0;
        at += (size_t)w;
    }
    uint8_t req[1 + BROKER_DOWNLOAD_NAME_MAX], back[2 + PATH_MAX];
    req[0] = (uint8_t)!!show;
    memcpy(req + 1, name, k);
    size_t n = 0;
    const int r = request(BROKER_SAVE_DOWNLOAD, req, 1 + k, fd, back, sizeof back - 1, &n, NULL, 10000);
    close(fd);
    if (r < 0) return hos_broker_running() ? 0 : -1;
    if (r != BROKER_OK || n < 3) return 0;
    if (where) *where = back[0];
    if (dir && cap && n - 2 < cap) memcpy(dir, back + 2, n - 2), dir[n - 2] = 0;
    return 1;
}

int hos_broker_trust_set(const char *id, const char *key, const char *value) {
    if (!hos_broker_running()) return -1;
    char payload[BROKER_PAYLOAD_MAX];
    const size_t n = id && key && value ? broker_trust_request(payload, sizeof payload, id, key, value) : 0;
    return n && request(BROKER_TRUST, payload, n, -1, NULL, 0, NULL, NULL, 5000) == BROKER_OK;
}

int hos_broker_dbus_proxy(char *out, size_t cap) {
    if (!hos_broker_running()) return -1;
    char path[256];
    size_t n = 0;
    if (request(BROKER_DBUS_PROXY, NULL, 0, -1, path, sizeof path - 1, &n, NULL, 3000) != BROKER_OK || !n || n >= cap) return 0;
    path[n] = 0;
    if (strlen(path) != n || path[0] != '/') return 0;
    memcpy(out, path, n + 1);
    return 1;
}

int hos_broker_net_channel(void) {
    if (!hos_broker_running()) return -1;
    int fd = -1;
    if (request(BROKER_NET_CHANNEL, NULL, 0, -1, NULL, 0, NULL, &fd, 3000) != BROKER_OK) {
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
}

/* ===================================================== the broker ===================================================== */
typedef struct {
    pid_t pid;
    int reaped;
    int out, channel;   /* curl's output, the channel to answer */
    size_t n;
    char *buf;
    int64_t until;
} Send;

#ifdef HOS_BROKER_TEST   /* (tests/test_broker_frame.py: the policies called directly, the programs only recorded) */
#define BROKER_FN
pid_t hos_broker_test_run(const char *path, char *const *argv, int in, int out);
#else
#define BROKER_FN static
#endif

static int channels[CHANNELS_MAX];
static Send job = {0, 0, -1, -1, 0, NULL, 0};   /* (a performance summary's send, one at a time) */
static int perf_sends, downloads;
static int64_t saved_at;
static int game_channel = -1;   /* (the channel the broker was started with: the game's, which a restart hands down) */
static int trust_records;       /* BROKER_TRUST's records this run (BROKER_TRUST_RECORDS_MAX) */
/* BROKER_TRUST: a narrowing of the trust file the game named at the broker's start (trust_file), a grant taken back, for the
   game's own channel alone, BROKER_TRUST_RECORDS_MAX a run; code accepted and an unsafe grant added are refused
   (game/game.h game_trust_record). Said on stderr; shown to nobody */
static int trust_record(int c, const void *payload, size_t n) {
    char why[300];
    if (c != game_channel) return BROKER_E_POLICY;
    if (trust_records >= BROKER_TRUST_RECORDS_MAX) return BROKER_E_BUSY;
    const int r = game_trust_record(trust_file, payload, n, why, sizeof why);
    fprintf(stderr, "broker: trust: %s\n", why);
    if (r == 0) trust_records++;
    return r == 0 ? BROKER_OK : r == 1 ? BROKER_E_POLICY : BROKER_E_FAILED;
}
static int net_serving;         /* (atomic) a net channel is being served */
static int64_t opened_at;
static char perf_reports[1024], issue_prefix[1024], roots[2][PATH_MAX];
static const char longshot_pages[] = "https://git.magicbean.dev/MagicBeanDev/Longshot/";

/* the environment for a program of the system's: without the game's library paths and preloads */
static char **system_env(void) {
    size_t n = 0, k = 0;
    while (environ && environ[n]) n++;
    char **env = (char **)malloc((n + 1) * sizeof *env);
    if (!env) return NULL;
    for (size_t i = 0; i < n; i++)
        if (strncmp(environ[i], "LD_LIBRARY_PATH=", 16) && strncmp(environ[i], "LD_PRELOAD=", 11)) env[k++] = environ[i];
    env[k] = NULL;
    return env;
}
/* a program of the system's, its output nowhere (in: its standard input, -1 none; out: its standard output, -1 nowhere) */
static pid_t run(const char *path, char *const *argv, int in, int out) {
#ifdef HOS_BROKER_TEST
    return hos_broker_test_run(path, argv, in, out);
#endif
    char **env = system_env();
    if (!env) return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (in >= 0) posix_spawn_file_actions_adddup2(&fa, in, 0);
    else posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (out >= 0) posix_spawn_file_actions_adddup2(&fa, out, 1);
    else posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    const int err = path[0] == '/' ? posix_spawn(&pid, path, &fa, NULL, argv, env) : posix_spawnp(&pid, path, &fa, NULL, argv, env);
    posix_spawn_file_actions_destroy(&fa);
    free(env);
    return err ? -1 : pid;
}

static void reply(int c, uint16_t type, int result, const void *data, size_t n, int fd) {
    uint8_t buf[BROKER_PAYLOAD_MAX];
    if (n > sizeof buf - 4) n = sizeof buf - 4;
    broker_put32(buf, (uint32_t)result);
    if (n) memcpy(buf + 4, data, n);
    broker_send(c, (uint16_t)(type | BROKER_REPLY), buf, n + 4, fd);
}
static int add_channel(int fd) {
    for (int i = 0; i < CHANNELS_MAX; i++)
        if (channels[i] < 0) {
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
            channels[i] = fd;
            return 1;
        }
    return 0;
}
static void drop_channel(int i) {
    if (job.channel == channels[i]) job.channel = -1;   /* (the send goes on; its answer has nowhere to go) */
    if (game_channel == channels[i]) game_channel = -1;   /* (its number may come back as another channel's) */
    close(channels[i]);
    channels[i] = -1;
}

static int write_all_file(int fd, const char *p, size_t n) {
    while (n) {
        const ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return 0;
        p += w, n -= (size_t)w;
    }
    return 1;
}

/* The broker's own folder for the copies it opens, $XDG_RUNTIME_DIR (or /tmp)/longshot-open-<pid>-XXXXXX, 0700: the confined
   game has no rule to write in it. Bounded: at most OPEN_COPIES copies and OPEN_COPIES_MAX bytes in all, the oldest removed
   first (a copy lives through several opens, at one a second: time enough for the viewer to read it); removed whole when
   the broker exits, and a folder a broker that is gone left behind (it crashed) removed at the next one's first open */
#define BROKER_OPEN_COPY_MAX (64ll << 20)
#define OPEN_COPIES 4
#define OPEN_COPIES_MAX (64ll << 20)
static char open_dir[PATH_MAX];
static struct {
    char path[PATH_MAX + 32];
    long long size;
} open_copies[OPEN_COPIES];
static unsigned open_seq;

static void remove_dir_files(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));)
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) unlinkat(dirfd(d), e->d_name, 0);
    closedir(d);
    rmdir(dir);
}
static void open_copies_clear(void) {
    for (int i = 0; i < OPEN_COPIES; i++) open_copies[i].path[0] = 0, open_copies[i].size = 0;
    if (open_dir[0]) remove_dir_files(open_dir);
    open_dir[0] = 0;
}
/* the folders, in base, of brokers no longer running (their pid gone) */
static void open_dirs_stale(const char *base) {
    DIR *d = opendir(base);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        if (strncmp(e->d_name, "longshot-open-", 14)) continue;
        char *end;
        const long pid = strtol(e->d_name + 14, &end, 10);
        if (pid <= 0 || *end != '-' || !(kill((pid_t)pid, 0) != 0 && errno == ESRCH)) continue;
        struct stat st;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) continue;
        char path[PATH_MAX];
        if (snprintf(path, sizeof path, "%s/%s", base, e->d_name) < (int)sizeof path) remove_dir_files(path);
    }
    closedir(d);
}

/* A file the game may write (logs/, bug-reports/) copied, for xdg-open, into the broker's own folder (above), under a name
   of the broker's (open-N.<ext>): the file opened without following a link and checked to be the one realpath and stat saw,
   so a link swapped in after the check is never what the viewer opens. target: the copy's path. 0 when it changed, is too
   large, or the copy failed */
static int open_copy(const char *real, const struct stat *seen, char *target, size_t cap) {
    const int fd = open(real, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_dev != seen->st_dev || st.st_ino != seen->st_ino ||
        st.st_size > BROKER_OPEN_COPY_MAX)
        return close(fd), 0;
    if (!open_dir[0]) {
        const char *base = getenv("XDG_RUNTIME_DIR");
        base = base && base[0] == '/' ? base : "/tmp";
        open_dirs_stale(base);
        snprintf(open_dir, sizeof open_dir, "%s/longshot-open-%ld-XXXXXX", base, (long)getpid());
        if (!mkdtemp(open_dir)) return open_dir[0] = 0, close(fd), 0;
    }
    /* room: the oldest copies removed until this one fits (at its size now; the copy below stops at the total too) */
    const int slot = (int)(open_seq % OPEN_COPIES);
    long long total = 0;
    for (int i = 0; i < OPEN_COPIES; i++) total += open_copies[i].size;
    for (unsigned k = 0; k < OPEN_COPIES; k++) {
        const int i = (int)((open_seq + k) % OPEN_COPIES);   /* (oldest first: slot, the one reused, is the oldest) */
        if (i != slot && total + st.st_size <= OPEN_COPIES_MAX) break;
        if (open_copies[i].path[0]) unlink(open_copies[i].path);
        total -= open_copies[i].size;
        open_copies[i].path[0] = 0, open_copies[i].size = 0;
    }
    const char *ext = strrchr(real, '.');   /* (.txt, .log or .json: broker_path_allowed) */
    if (!ext || snprintf(target, cap, "%s/open-%u%s", open_dir, open_seq, ext) >= (int)cap) return close(fd), 0;
    open_seq++;
    const int w = open(target, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (w < 0) return close(fd), 0;
    int ok = 1;
    long long at = 0;
    char buf[65536];
    while (ok) {
        const ssize_t r = pread(fd, buf, sizeof buf, (off_t)at);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) break;
        ok = r > 0 && at + r <= BROKER_OPEN_COPY_MAX && total + at + r <= OPEN_COPIES_MAX && write_all_file(w, buf, (size_t)r);
        at += r > 0 ? r : 0;
    }
    close(fd);
    ok = close(w) == 0 && ok;
    if (!ok) return unlink(target), 0;
    snprintf(open_copies[slot].path, sizeof open_copies[slot].path, "%s", target);
    open_copies[slot].size = at;
    return 1;
}

/* real (a folder, links already followed by realpath) walked again a part at a time without following a link, and the
   folder reached checked to be the one stat saw: a link swapped in after the check is refused. (The file manager xdg-open
   starts opens the path itself, later: what a swap in that window can show is a folder, never a program run) */
static int dir_still_same(const char *real, const struct stat *seen) {
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    char part[PATH_MAX];
    for (const char *p = real; fd >= 0 && *p;) {
        while (*p == '/') p++;
        const size_t n = strcspn(p, "/");
        if (!n) break;
        if (n >= sizeof part) return close(fd), 0;
        memcpy(part, p, n), part[n] = 0;
        p += n;
        const int next = openat(fd, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd);
        fd = next;
    }
    if (fd < 0) return 0;
    struct stat st;
    const int same = fstat(fd, &st) == 0 && S_ISDIR(st.st_mode) && st.st_dev == seen->st_dev && st.st_ino == seen->st_ino;
    close(fd);
    return same;
}

BROKER_FN int open_thing(const uint8_t *what, size_t n) {
    char text[BROKER_URL_MAX + 1];
    if (!n || n > BROKER_URL_MAX || memchr(what, 0, n)) return BROKER_E_FRAME;
    memcpy(text, what, n);
    text[n] = 0;
    /* one a second, checked before anything is copied; an open the policy refuses does not count */
    const int64_t t = now_ms();
    if (opened_at && t - opened_at < 1000) return BROKER_E_BUSY;
    char target[PATH_MAX + 32];
    if (!strncmp(text, "https://", 8)) {
        const char *prefixes[] = {issue_prefix, longshot_pages};
        if (!broker_url_allowed(text, n, prefixes, 2)) return BROKER_E_POLICY;
        snprintf(target, sizeof target, "%s", text);
    } else {
        char real[PATH_MAX];
        struct stat st;
        const char *root_list[] = {roots[0], roots[1]};
        if (text[0] != '/' || !realpath(text, real) || stat(real, &st) != 0 ||
            !broker_path_allowed(real, S_ISDIR(st.st_mode), root_list, 2) || !(S_ISDIR(st.st_mode) || S_ISREG(st.st_mode)))
            return BROKER_E_POLICY;
        opened_at = t;   /* (from here a copy may be made: it counts even when it fails) */
        if (S_ISDIR(st.st_mode)) {
            if (!dir_still_same(real, &st)) return BROKER_E_POLICY;
            snprintf(target, sizeof target, "%s", real);
        } else if (!open_copy(real, &st, target, sizeof target))
            return BROKER_E_POLICY;
    }
    opened_at = t;
    char *argv[] = {(char *)"xdg-open", target, NULL};
    return run("xdg-open", argv, -1, -1) > 0 ? BROKER_OK : BROKER_E_FAILED;
}

static int find_curl(char *out, size_t cap) {
#ifdef HOS_BROKER_TEST
    return snprintf(out, cap, "curl") > 0;
#endif
    static const char *const places[] = {"/usr/bin/curl", "/bin/curl", "/usr/local/bin/curl", "/run/host/usr/bin/curl"};
    for (size_t i = 0; i < sizeof places / sizeof places[0]; i++)
        if (access(places[i], X_OK) == 0) return snprintf(out, cap, "%s", places[i]) > 0;
    return 0;
}
/* fd's bytes, at most max, copied into a file of the broker's own (a memfd), positioned at its start: what curl sends is
   what was checked, though the game may still write the file it handed over (it was sized with fstat, and curl reads to the
   end). -1 when the file holds more than max by now, or the copy failed */
static int private_copy(int fd, long long max) {
    const int m = memfd_create("longshot-send", MFD_CLOEXEC);
    if (m < 0) return -1;
    char buf[65536];
    long long at = 0;
    for (;;) {
        const ssize_t r = pread(fd, buf, sizeof buf, (off_t)at);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 || at + r > max || (r > 0 && !write_all_file(m, buf, (size_t)r))) return close(m), -1;
        if (r == 0) break;
        at += r;
    }
    return lseek(m, 0, SEEK_SET) == 0 ? m : (close(m), -1);
}
/* A performance summary (fd: a plain file of at most BROKER_PERF_MAX) posted to the stamp's perf_reports= address, as
   gpu/vk/perf_curl.cpp posts it unconfined: -1 started (answered when curl is done), else why not */
BROKER_FN int perf_send(int c, int fd) {
    struct stat st;
    char curl[64];
    Send *j = &job;
    const int have = fd >= 0 && fstat(fd, &st) == 0;
    const int allowed = broker_perf_allowed(have && S_ISREG(st.st_mode), have ? (long long)st.st_size : 0, perf_reports[0] != 0,
                                            j->pid > 0, perf_sends);
    if (allowed != BROKER_OK) return allowed;
    if (!find_curl(curl, sizeof curl)) return BROKER_E_NONE;
    const int copy = private_copy(fd, BROKER_PERF_MAX);
    if (copy < 0) return BROKER_E_POLICY;
    int out[2];
    if (pipe2(out, O_CLOEXEC)) return close(copy), BROKER_E_FAILED;
    char *argv[] = {curl, (char *)"--disable", (char *)"--silent", (char *)"--show-error", (char *)"--max-time", (char *)"8",
                    (char *)"--connect-timeout", (char *)"3", (char *)"--proto", (char *)"=https", (char *)"--header",
                    (char *)"Content-Type: application/json", (char *)"--user-agent", (char *)"longshot-perf",
                    (char *)"--data-binary", (char *)"@-", (char *)"--output", (char *)"/dev/null", (char *)"--write-out",
                    (char *)"\n@@status %{http_code}", perf_reports, NULL};
    const pid_t pid = run(curl, argv, copy, out[1]);
    close(out[1]), close(copy);
    if (pid <= 0) return close(out[0]), BROKER_E_FAILED;
    fcntl(out[0], F_SETFL, fcntl(out[0], F_GETFL) | O_NONBLOCK);
    perf_sends++;
    j->pid = pid, j->out = out[0], j->channel = c, j->n = 0, j->until = now_ms() + 12000;
    j->buf = (char *)malloc(CURL_OUT_MAX);
    return -1;
}
/* a send's curl done (or out of time): its status to the channel that asked */
static void send_done(Send *j, int timed_out) {
    if (!j->reaped) {
        if (timed_out) kill(j->pid, SIGKILL);
        waitpid(j->pid, NULL, 0);
    }
    size_t body = 0;
    const int status = !timed_out && j->buf ? broker_curl_status(j->buf, j->n, &body) : 0;
    if (j->channel >= 0) {
        uint8_t data[4];
        broker_put32(data, (uint32_t)status);
        reply(j->channel, BROKER_PERF_SEND, status ? BROKER_OK : BROKER_E_FAILED, data, sizeof data, -1);
    }
    close(j->out);
    free(j->buf);
    memset(j, 0, sizeof *j);
    j->out = j->channel = -1;
}

/* The player's Downloads folder, as their desktop names it (user-dirs.dirs' XDG_DOWNLOAD_DIR), else ~/Downloads, else the
   home folder (*where 1): 1 with it in out */
static int downloads_dir(char *out, size_t cap, int *where) {
    const char *home = getenv("HOME");
    struct stat st;
    *where = 0;
    if (!home || home[0] != '/') return 0;
    const char *conf = getenv("XDG_CONFIG_HOME");
    char path[PATH_MAX], text[4096];
    if (conf && conf[0] == '/') snprintf(path, sizeof path, "%s/user-dirs.dirs", conf);
    else snprintf(path, sizeof path, "%s/.config/user-dirs.dirs", home);
    size_t n = 0;
    FILE *f = fopen(path, "rb");
    if (f) n = fread(text, 1, sizeof text - 1, f), fclose(f);
    text[n] = 0;
    if (broker_xdg_download_dir(text, home, out, cap) && stat(out, &st) == 0 && S_ISDIR(st.st_mode)) return 1;
    if (snprintf(out, cap, "%s/Downloads", home) < (int)cap && stat(out, &st) == 0 && S_ISDIR(st.st_mode)) return 1;
    *where = 1;
    return snprintf(out, cap, "%s", home) < (int)cap && stat(out, &st) == 0 && S_ISDIR(st.st_mode);
}
/* A file the game made (fd, a plain file or a memory file) saved under its name in the player's Downloads folder, the folder
   then opened when show: BROKER_OK with *where and the folder in dir, else why not. Only a name of Longshot's
   (broker_download_name_ok), never over a link or a file there, at most BROKER_DOWNLOADS_MAX a run and one every 2 s */
BROKER_FN int save_download(const uint8_t *payload, size_t n, int fd, char *dir, size_t cap, int *where) {
    struct stat st;
    char name[BROKER_DOWNLOAD_NAME_MAX + 1], path[PATH_MAX + 80], part[PATH_MAX + 90];
    if (n < 2 || n - 1 > BROKER_DOWNLOAD_NAME_MAX || payload[0] > 1) return BROKER_E_FRAME;
    memcpy(name, payload + 1, n - 1);
    name[n - 1] = 0;
    if (!broker_download_name_ok(name, n - 1)) return BROKER_E_POLICY;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || (unsigned long long)st.st_size > BROKER_DOWNLOAD_MAX)
        return BROKER_E_POLICY;
    const int64_t t = now_ms();
    if (downloads >= BROKER_DOWNLOADS_MAX || (saved_at && t - saved_at < 2000)) return BROKER_E_BUSY;
    if (!downloads_dir(dir, cap, where)) return BROKER_E_NONE;
    saved_at = t, downloads++;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    snprintf(part, sizeof part, "%s.new", path);
    unlink(part);   /* (a save that stopped halfway; a link is removed, not followed) */
    const int w = open(part, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (w < 0) return BROKER_E_FAILED;
    int ok = 1;
    char buf[65536];
    for (off_t at = 0; ok && at < st.st_size;) {
        const ssize_t r = pread(fd, buf, sizeof buf, at);
        if (r < 0 && errno == EINTR) continue;
        ok = r > 0 && write_all_file(w, buf, (size_t)r);
        at += r > 0 ? r : 0;
    }
    ok = close(w) == 0 && ok;
    ok = ok && rename(part, path) == 0;
    if (!ok) return unlink(part), BROKER_E_FAILED;
    if (payload[0]) {   /* (the folder it went into: a folder, so the file manager, never a program) */
        char *argv[] = {(char *)"xdg-open", dir, NULL};
        run("xdg-open", argv, -1, -1);
    }
    return BROKER_OK;
}

#if BROKER_HAS_NET
/* mods' network: the engine's loop on its channel, until the game closes it */
static void *net_thread(void *arg) {
    broker_net_serve((int)(intptr_t)arg);   /* (closes the channel) */
    __atomic_store_n(&net_serving, 0, __ATOMIC_RELEASE);
    return NULL;
}
#endif
/* a net channel for the game: its fd (the game's end, to send) or -BROKER_E_* */
BROKER_FN int net_channel(int c) {
    if (c != game_channel) return -BROKER_E_POLICY;   /* (the side channel has none to ask for) */
#if !BROKER_HAS_NET
    (void)net_serving;
    return -BROKER_E_NONE;   /* (no engine in this build) */
#else
    int expect = 0;
    if (!__atomic_compare_exchange_n(&net_serving, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return -BROKER_E_BUSY;
    int pair[2];
    pthread_t t;
    pthread_attr_t a;
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair)) {
        __atomic_store_n(&net_serving, 0, __ATOMIC_RELEASE);
        return -BROKER_E_FAILED;
    }
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    const int err = pthread_create(&t, &a, net_thread, (void *)(intptr_t)pair[0]);
    pthread_attr_destroy(&a);
    if (err) {
        close(pair[0]), close(pair[1]);
        __atomic_store_n(&net_serving, 0, __ATOMIC_RELEASE);
        return -BROKER_E_FAILED;
    }
    return pair[1];
#endif
}

static void serve(int i, uint8_t *buf) {
    const int c = channels[i];
    BrokerFrame f;
    int fd = -1;
    const int got = broker_recv(c, buf, BUF_CAP, 0, &f, &fd);
    if (got == 2) return;
    if (got != BROKER_PARSE_OK) {   /* (gone, or a frame that broke the rules: the channel is dropped) */
        if (fd >= 0) close(fd);
        drop_channel(i);
        return;
    }
    switch (f.type) {
    case BROKER_HELLO: {
        uint8_t back[8];
        broker_put32(back, BROKER_VERSION);
        broker_put32(back + 4, (1u << BROKER_HELLO) | (1u << BROKER_CHANNEL) | (1u << BROKER_OPEN) |
                                   (BROKER_HAS_NET ? 1u << BROKER_NET_CHANNEL : 0u) |
                                   (1u << BROKER_DBUS_PROXY) | (1u << BROKER_PERF_SEND) | (1u << BROKER_SAVE_DOWNLOAD) |
                                   (1u << BROKER_TRUST));
        const int same = f.length == 4 && broker_le32(f.payload) == BROKER_VERSION;
        reply(c, f.type, same ? BROKER_OK : BROKER_E_FRAME, back, sizeof back, -1);
        break;
    }
    case BROKER_CHANNEL: {
        int pair[2];
        int free_slot = 0;
        for (int k = 0; k < CHANNELS_MAX; k++) free_slot += channels[k] < 0;
        if (f.length || !free_slot) {
            reply(c, f.type, f.length ? BROKER_E_FRAME : BROKER_E_BUSY, NULL, 0, -1);
        } else if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair)) {
            reply(c, f.type, BROKER_E_FAILED, NULL, 0, -1);
        } else {
            add_channel(pair[0]);
            reply(c, f.type, BROKER_OK, NULL, 0, pair[1]);
            close(pair[1]);
        }
        break;
    }
    case BROKER_OPEN: reply(c, f.type, open_thing(f.payload, f.length), NULL, 0, -1); break;
    case BROKER_PERF_SEND: {
        const int r = f.length ? BROKER_E_FRAME : perf_send(c, fd);
        if (r >= 0) reply(c, f.type, r, NULL, 0, -1);
        break;
    }
    case BROKER_SAVE_DOWNLOAD: {
        uint8_t back[2 + PATH_MAX];
        int where = 0;
        back[2] = 0;
        const int r = save_download(f.payload, f.length, fd, (char *)back + 2, sizeof back - 2, &where);
        back[0] = (uint8_t)where, back[1] = 0;
        reply(c, f.type, r, back, r == BROKER_OK ? 2 + strlen((char *)back + 2) : 0, -1);
        break;
    }
    case BROKER_DBUS_PROXY: {
        char path[256];
        const int r = f.length ? BROKER_E_FRAME : c != game_channel ? BROKER_E_POLICY
                      : hos_broker_dbus_start(path, sizeof path) ? BROKER_OK : BROKER_E_NONE;
        reply(c, f.type, r, r == BROKER_OK ? path : NULL, r == BROKER_OK ? strlen(path) : 0, -1);
        break;
    }
    case BROKER_TRUST: reply(c, f.type, trust_record(c, f.payload, f.length), NULL, 0, -1); break;
    case BROKER_NET_CHANNEL: {
        const int r = f.length ? -BROKER_E_FRAME : net_channel(c);
        reply(c, f.type, r >= 0 ? BROKER_OK : -r, NULL, 0, r >= 0 ? r : -1);
        if (r >= 0) close(r);
        break;
    }
    }
    if (fd >= 0) close(fd);
}

/* the folders and addresses this broker allows, from the game folder it was given (before the game was confined) */
BROKER_FN void read_policy(const char *game_dir) {
    char path[PATH_MAX + 32];
    static const char *const leaves[] = {"logs", "bug-reports"};
    /* (an organized folder's, #2708: its image in data/, its logs and crash records in diagnostics/) */
    snprintf(path, sizeof path, "%s/data/image.bin", game_dir);
    const char *const in = access(path, F_OK) == 0 ? "diagnostics/" : "";
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%s%s", game_dir, in, leaves[i]);
        mkdir(path, 0755);   /* (made here if the game has not yet: a root that is not there is no root, and nothing opens) */
        if (!realpath(path, roots[i])) roots[i][0] = 0;
    }
    snprintf(path, sizeof path, "%s/longshot_version.txt", game_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    static char stamp[16 << 10];
    const size_t n = fread(stamp, 1, sizeof stamp - 1, f);
    fclose(f);
    stamp[n] = 0;
    char issue[1024];
    if (!broker_stamp_address(stamp, "perf_reports", perf_reports, sizeof perf_reports)) perf_reports[0] = 0;
    if (broker_stamp_address(stamp, "crash_issue", issue, sizeof issue)) {
        issue[strcspn(issue, "?#")] = 0;   /* (the issue's page and below; its query is the client's to add) */
        snprintf(issue_prefix, sizeof issue_prefix, "%s", issue);
    }
}

#ifdef HOS_BROKER_TEST
void hos_broker_test_setup(const char *game_dir) {
    opened_at = 0, game_channel = -1, perf_sends = 0, downloads = 0, saved_at = 0, trust_records = 0;
    read_policy(game_dir);
}
void hos_broker_test_open_again(void) { opened_at = 0, saved_at = 0; }
void hos_broker_test_open_clear(void) { open_copies_clear(); }
const char *hos_broker_test_open_dir(void) { return open_dir; }
void hos_broker_test_game_channel(int c) { game_channel = c; }
int hos_broker_test_trust(int c, const void *payload, size_t n) { return trust_record(c, payload, n); }
#endif

static void close_others(int keep) {
    int fds[512], n = 0;
    DIR *d = opendir("/proc/self/fd");
    if (!d) return;
    const int own = dirfd(d);
    for (struct dirent *e; (e = readdir(d)) && n < 512;) {
        const int fd = atoi(e->d_name);
        if (fd > 2 && fd != own && fd != keep) fds[n++] = fd;
    }
    closedir(d);
    for (int i = 0; i < n; i++) close(fds[i]);
}

int hos_broker_main(int argc, char **argv) {
    if (argc < 4 || strcmp(argv[1], "--broker")) return -1;
    const int first = atoi(argv[2]);
    if (first < 3 || !is_channel(first)) return 2;
    close_others(first);
    prctl(PR_SET_NAME, "longshot-broker", 0, 0, 0);
    /* (no core dump, and no /proc/<pid>/mem, environ or ptrace for another process of this user: a confined game is kept
       from the broker by Landlock's ptrace rule already; this keeps everyone else out too) */
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < CHANNELS_MAX; i++) channels[i] = -1;
    job.out = job.channel = -1;
    fcntl(first, F_SETFD, FD_CLOEXEC);
    add_channel(first);
    game_channel = first;
    read_policy(argv[3]);
    bgr_roots_of_game(argv[3]);   /* (the mods' manifests: read at each network grant, never taken from the game) */
    hos_broker_trust_file(argc > 4 ? argv[4] : "");   /* (named by the game before it was confined) */
    static uint8_t buf[BUF_CAP];
    for (;;) {
        struct pollfd p[CHANNELS_MAX + 1];
        int who[CHANNELS_MAX + 1], n = 0, live = 0;
        for (int i = 0; i < CHANNELS_MAX; i++)
            if (channels[i] >= 0) p[n] = (struct pollfd){channels[i], POLLIN, 0}, who[n++] = i, live++;
        if (job.pid > 0) p[n] = (struct pollfd){job.out, POLLIN, 0}, who[n++] = 1000, live++;
        if (!live) break;   /* (the game and its side channel have gone) */
        const int r = poll(p, (nfds_t)n, 500);
        for (pid_t w; (w = waitpid(-1, NULL, WNOHANG)) > 0;)   /* (xdg-open reaped; curl's output is read to its end) */
            if (w == job.pid) job.reaped = 1;
        if (r < 0 && errno != EINTR) break;
        for (int k = 0; r > 0 && k < n; k++) {
            if (!p[k].revents) continue;
            if (who[k] < 100) {
                if (channels[who[k]] == p[k].fd) serve(who[k], buf);
            } else if (job.out >= 0) {
                Send *j = &job;
                for (;;) {
                    char tmp[4096];
                    const ssize_t got = read(j->out, tmp, sizeof tmp);
                    if (got > 0) {
                        const size_t room = j->buf ? CURL_OUT_MAX - j->n : 0;
                        const size_t k2 = (size_t)got < room ? (size_t)got : room;
                        if (k2) memcpy(j->buf + j->n, tmp, k2), j->n += k2;
                        continue;
                    }
                    if (got == 0 || (got < 0 && errno != EAGAIN && errno != EINTR)) send_done(j, 0);   /* (curl is done) */
                    break;
                }
            }
        }
        if (job.pid > 0 && now_ms() > job.until) send_done(&job, 1);
    }
    open_copies_clear();   /* (the copies it opened: the game has gone) */
    return 0;
}
#else
/* (Windows: host/broker_windows.c, the outer process of host/sandbox_windows.c's relaunch) */
typedef int broker_linux_unused;
#endif
