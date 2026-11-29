/* (longshot) The network broker (broker.h, docs/dev/reference/sandbox.md#the-broker): a process of its own that the game starts before it
   confines itself (host/sandbox_linux.c), the same executable started as `longshot-game --broker <fd> <game folder>`, which main()
   hands here first thing so it starts nothing of the game. It holds what the confined game may not: mods' network and the session bus's filter (links, logs, bug reports,
   performance summaries, downloads and the trust file are the builder's ops on the game's channel: build_driver::broker).
   It answers over SOCK_SEQPACKET channels (broker_frame.h): the game's, given at its start, and those it asks for
   (BROKER_CHANNEL). It ends when every channel it serves has closed: after the game is gone. It is not confined itself yet (a Landlock of
   its own is for later); what it does is limited by what it takes:
   - mods' network and local IPC (spec 9.4, host/broker_net.c): a channel of its own for the game, one at a time, which the
     engine serves on a thread of the broker's with every check it makes in-process (grants, the address rule and its
     pinning, the endpoints the build's own mods declare, limits); libcurl is loaded at the first WebSocket or fetch. A
     build without the engine (no host/broker_net.h yet) answers BROKER_E_NONE;
   - (the trust file's narrowing: the builder's `trust`, build_driver::broker)
   - the session bus: a socket of the broker's (host/broker_dbus.c) that lets the screensaver's inhibit and gamemode's calls
     through to the real bus, and nothing else;
   - (a performance summary: the builder's `perf_send`; a download: its `save_download`, build_driver::broker) */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "broker.h"
#include "../game/game.h"    /* (game_builder_*: the builder's ops, over the game's channel) */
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
    char *argv[] = {(char *)"longshot-broker", (char *)"--broker", (char *)"3", dir, NULL};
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

/* (the builder opens it: the `open` op of the game's channel, game/game.h game_builder_open) */
int hos_broker_open(const char *what) { return game_builder_open(what); }

/* (the builder posts it: the `perf_send` op of the game's channel, game/game.h game_builder_perf_send; the path made
   whole here, as the builder checks it against the game folder's perf_pending/) */
int hos_broker_perf_send(const char *path) {
    char *full = path ? realpath(path, NULL) : NULL;
    if (!full) return 0;
    const int r = game_builder_perf_send(full);
    free(full);
    return r;
}

/* (the builder saves it: the `save_download` op of the game's channel, game/game.h game_builder_save_download, the bytes a
   memory file beside the request) */
int hos_broker_save_download(const char *name, const void *data, size_t size, int show, char *dir, size_t cap, int *where) {
    return game_builder_save_download(name, data, size, show, dir, cap, where);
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
#ifdef HOS_BROKER_TEST   /* (tests/test_broker_frame.py: the policies called directly, the programs only recorded) */
#define BROKER_FN
#else
#define BROKER_FN static
#endif

static int channels[CHANNELS_MAX];
static int game_channel = -1;   /* (the channel the broker was started with: the game's, which a restart hands down) */
static int net_serving;         /* (atomic) a net channel is being served */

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
    if (game_channel == channels[i]) game_channel = -1;   /* (its number may come back as another channel's) */
    close(channels[i]);
    channels[i] = -1;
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
        broker_put32(back + 4, (1u << BROKER_HELLO) | (1u << BROKER_CHANNEL) |
                                   (BROKER_HAS_NET ? 1u << BROKER_NET_CHANNEL : 0u) |
                                   (1u << BROKER_DBUS_PROXY));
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
    case BROKER_OPEN: reply(c, f.type, BROKER_E_NONE, NULL, 0, -1); break;   /* (the builder's `open` now) */
    case BROKER_PERF_SEND: reply(c, f.type, BROKER_E_NONE, NULL, 0, -1); break;   /* (the builder's `perf_send` now) */
    case BROKER_SAVE_DOWNLOAD: reply(c, f.type, BROKER_E_NONE, NULL, 0, -1); break;   /* (the builder's `save_download` now) */
    case BROKER_DBUS_PROXY: {
        char path[256];
        const int r = f.length ? BROKER_E_FRAME : c != game_channel ? BROKER_E_POLICY
                      : hos_broker_dbus_start(path, sizeof path) ? BROKER_OK : BROKER_E_NONE;
        reply(c, f.type, r, r == BROKER_OK ? path : NULL, r == BROKER_OK ? strlen(path) : 0, -1);
        break;
    }
    case BROKER_TRUST: reply(c, f.type, BROKER_E_NONE, NULL, 0, -1); break;   /* (the builder's `trust` now) */
    case BROKER_NET_CHANNEL: {
        const int r = f.length ? -BROKER_E_FRAME : net_channel(c);
        reply(c, f.type, r >= 0 ? BROKER_OK : -r, NULL, 0, r >= 0 ? r : -1);
        if (r >= 0) close(r);
        break;
    }
    }
    if (fd >= 0) close(fd);
}

#ifdef HOS_BROKER_TEST
void hos_broker_test_setup(const char *game_dir) {
    (void)game_dir;
    game_channel = -1;
}
void hos_broker_test_game_channel(int c) { game_channel = c; }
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
    fcntl(first, F_SETFD, FD_CLOEXEC);
    add_channel(first);
    game_channel = first;
    bgr_roots_of_game(argv[3]);   /* (the mods' manifests: read at each network grant, never taken from the game) */
    static uint8_t buf[BUF_CAP];
    for (;;) {
        struct pollfd p[CHANNELS_MAX + 1];
        int who[CHANNELS_MAX + 1], n = 0, live = 0;
        for (int i = 0; i < CHANNELS_MAX; i++)
            if (channels[i] >= 0) p[n] = (struct pollfd){channels[i], POLLIN, 0}, who[n++] = i, live++;
        if (!live) break;   /* (the game and its side channel have gone) */
        const int r = poll(p, (nfds_t)n, 500);
        if (r < 0 && errno != EINTR) break;
        for (int k = 0; r > 0 && k < n; k++) {
            if (!p[k].revents) continue;
            if (channels[who[k]] == p[k].fd) serve(who[k], buf);
        }
    }
    return 0;
}
#else
/* (Windows: host/broker_windows.c, the outer process of host/sandbox_windows.c's relaunch) */
typedef int broker_linux_unused;
#endif
