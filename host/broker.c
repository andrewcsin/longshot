/* (longshot) The network broker (broker.h, docs/dev/reference/sandbox.md#the-broker): a process of its own that the game starts before it
   confines itself (host/sandbox_linux.c), the same executable started as `longshot --broker <fd> <game folder>`, which main()
   hands here first thing so it starts nothing of the game. It holds what the confined game may not: Discord's local socket,
   the network (a crash report, sent with the system's curl), and the desktop (xdg-open for a link or a folder). It answers
   over SOCK_SEQPACKET channels (broker_frame.h): the game's, given at its start, and one more for each child the game asks
   one for (the crash window's helper). It ends when every channel and stream it serves has closed: after the game and its
   crash window are gone. It is not confined itself yet (a Landlock of its own is for later); what it does is limited by
   what it takes:
   - Discord: a stream relayed frame by frame, the game's side checked (the handshake and SET_ACTIVITY only), at most 2;
   - a crash report: to the crash_reports= address of the game folder's longshot_version.txt, read here before the game was
     confined (never an address a client names), https only, no redirect, a plain file of at most 8 MiB, 3 a run, one at a
     time;
   - opening: https links under the crash window's issue address and Longshot's pages; folders and .txt/.json/.log files
     under the game folder's logs/ and bug-reports/; at most one a second;
   - a systemd scope: for the process that asks (the kernel says which, SCM_CREDENTIALS) and the broker itself;
   - mods' network (spec 9.4, host/broker_net.c): a channel of its own for the game, one at a time, which the engine serves
     on a thread of the broker's with every check it makes in-process (grants, the address rule and its pinning, limits);
     libcurl is loaded at the first;
   - the session bus: a socket of the broker's (host/broker_dbus.c) that lets the screensaver's inhibit and gamemode's calls
     through to the real bus, and nothing else;
   - a performance summary: to the stamp's perf_reports= address, as the crash report goes, at most 64 a run, one at a time;
   - a file saved in the player's Downloads folder (the Insert menu's Save my pipeline list): a name of Longshot's only, never
     over a link, its folder opened after. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "broker.h"
#include "broker_net.h"   /* (mods' network: bnet_use_broker for the game, broker_net_serve for the broker) */

#ifdef __linux__
#include "broker_dbus.h"   /* (the session bus's filter) */
#include "broker_frame.h"
#include "hos_crash_dialog.h"   /* (hos_crash_stamp_address: the stamp read as the crash window reads it) */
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
#define STREAMS_MAX 2
#define CURL_OUT_MAX (64u << 10)
#define BUF_CAP (BROKER_HEADER + BROKER_PAYLOAD_MAX + 1)

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* =============================== the client's side: the game, the crash window's helper =============================== */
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
            const int got = broker_recv(c, buf, BUF_CAP, 1, &f, &fd, NULL);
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
int hos_broker_child_channel(void);
static int side_request(uint16_t type, const void *payload, size_t n, int send_fd, void *out, size_t out_cap, size_t *out_n,
                        int timeout_ms) {
    pthread_mutex_lock(&side_make);
    if (__atomic_load_n(&side, __ATOMIC_ACQUIRE) < 0) __atomic_store_n(&side, hos_broker_child_channel(), __ATOMIC_RELEASE);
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
int hos_broker_from_env(void) {
    const int fd = take_env_channel();
    if (fd >= 0) __atomic_store_n(&chan, fd, __ATOMIC_RELEASE);
    return fd;
}

// doc: docs/dev/reference/architecture.md#the-process-sandbox
int hos_broker_launch(const char *game_dir) {
    /* (a run the sandbox set out to confine: mods' network is the broker's or none, whether the broker starts or not) */
    bnet_use_broker(hos_broker_running, hos_broker_net_channel);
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

int hos_broker_child_channel(void) {
    int fd = -1;
    if (request(BROKER_CHANNEL, NULL, 0, -1, NULL, 0, NULL, &fd, 2000) != BROKER_OK) {
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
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

int hos_broker_discord_open(int index) {
    if (index < 0 || index > 9 || !hos_broker_running()) return -1;
    const uint8_t i = (uint8_t)index;
    int fd = -1;
    const int r = request(BROKER_DISCORD_OPEN, &i, 1, -1, NULL, 0, NULL, &fd, 3000);
    if (r != BROKER_OK) {
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
}

int hos_broker_open(const char *what) {
    if (!hos_broker_running()) return -1;
    const size_t n = what ? strlen(what) : 0;
    if (!n || n > BROKER_URL_MAX) return 0;
    return request(BROKER_OPEN, what, n, -1, NULL, 0, NULL, NULL, 5000) == BROKER_OK;
}

int hos_broker_crash_send(const char *path, char **body) {
    if (body) *body = NULL;
    if (!hos_broker_running()) return -1;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    static uint8_t out[BROKER_PAYLOAD_MAX];
    size_t n = 0;
    const int r = request(BROKER_CRASH_SEND, NULL, 0, fd, out, sizeof out, &n, NULL, 45000);
    close(fd);
    if (r != BROKER_OK || n < 4) return r < 0 ? -1 : 0;
    const int status = (int)broker_le32(out);
    if (body) {
        *body = (char *)malloc(n - 4 + 1);
        if (*body) memcpy(*body, out + 4, n - 4), (*body)[n - 4] = 0;
    }
    return status;
}

int hos_broker_own_scope(void) {
    if (!hos_broker_running()) return -1;
    return request(BROKER_OWN_SCOPE, NULL, 0, -1, NULL, 0, NULL, NULL, 3000) == BROKER_OK;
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
    int gfd, dfd;   /* the game's side (a stream pair's end), Discord's socket */
    BrokerDiscordReader from_game, from_discord;
} Stream;
typedef struct {
    pid_t pid;
    int reaped;
    int out, channel;   /* curl's output, the channel to answer */
    size_t n;
    char *buf;
    int64_t until;
    uint16_t type;      /* the request it answers: BROKER_CRASH_SEND, BROKER_PERF_SEND */
} Send;

#ifdef HOS_BROKER_TEST   /* (tests/test_broker_frame.py: the policies called directly, the programs only recorded) */
#define BROKER_FN
pid_t hos_broker_test_run(const char *path, char *const *argv, int in, int out);
#else
#define BROKER_FN static
#endif

static int channels[CHANNELS_MAX];
static Stream streams[STREAMS_MAX];
enum { JOB_CRASH = 0, JOB_PERF = 1, JOBS = 2 };
static Send jobs[JOBS] = {{0, 0, -1, -1, 0, NULL, 0, BROKER_CRASH_SEND}, {0, 0, -1, -1, 0, NULL, 0, BROKER_PERF_SEND}};
#define job jobs[JOB_CRASH]
static int perf_sends, downloads;
static int64_t saved_at;
static int sends, scoped_self, game_pid, self_pid;
static int game_channel = -1;   /* (the channel the broker was started with: the game's, which a restart hands down) */
static int net_serving;         /* (atomic) a net channel is being served */
static char pinned_id[24];   /* (the Discord application id of the first handshake: broker_discord_check) */
static int64_t opened_at;
static char reports[1024], perf_reports[1024], issue_prefix[1024], roots[2][PATH_MAX];
static const char longshot_pages[] = "https://git.magicbean.dev/MagicBeanDev/Longshot/";

/* the environment for a program of the system's: without the game's library paths and preloads (as the crash window's) */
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
            const int on = 1;
            setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &on, sizeof on);   /* (who asks: OWN_SCOPE) */
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
            channels[i] = fd;
            return 1;
        }
    return 0;
}
static void drop_channel(int i) {
    for (int j = 0; j < JOBS; j++)
        if (jobs[j].channel == channels[i]) jobs[j].channel = -1;   /* (the send goes on; its answer has nowhere to go) */
    if (game_channel == channels[i]) game_channel = -1;   /* (its number may come back as another channel's) */
    close(channels[i]);
    channels[i] = -1;
}

static int discord_connect(int index) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir) dir = getenv("TMPDIR");
    if (!dir) dir = "/tmp";
    static const char *const subs[] = {"", "app/com.discordapp.Discord/", "snap.discord/"};   /* (as host/discord_rpc.c) */
    for (size_t s = 0; s < sizeof subs / sizeof *subs; s++) {
        struct sockaddr_un a;
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        if (snprintf(a.sun_path, sizeof a.sun_path, "%s/%sdiscord-ipc-%d", dir, subs[s], index) >= (int)sizeof a.sun_path) continue;
        const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return -1;
        if (!connect(fd, (struct sockaddr *)&a, sizeof a)) return fd;
        close(fd);
    }
    return -1;
}
static void stream_close(Stream *s) {
    if (s->gfd >= 0) close(s->gfd);
    if (s->dfd >= 0) close(s->dfd);
    free(s->from_game.body), free(s->from_discord.body);
    memset(s, 0, sizeof *s);
    s->gfd = s->dfd = -1;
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
static int write_all(int fd, const uint8_t *p, size_t n) {
    while (n) {
        const ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd q = {fd, POLLOUT, 0};
            if (poll(&q, 1, 2000) <= 0) return 0;
            continue;
        }
        if (w <= 0) return 0;
        p += w, n -= (size_t)w;
    }
    return 1;
}
/* bytes from one side of a stream, passed on frame by frame: 0 when the stream is to close */
static int stream_pump(Stream *s, int from_game) {
    uint8_t chunk[4096];
    const int from = from_game ? s->gfd : s->dfd, to = from_game ? s->dfd : s->gfd;
    BrokerDiscordReader *r = from_game ? &s->from_game : &s->from_discord;
    const ssize_t got = recv(from, chunk, sizeof chunk, MSG_DONTWAIT);
    if (got < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    if (got == 0) return 0;
    size_t at = 0;
    while (at < (size_t)got) {
        int done = 0;
        at += broker_discord_feed(r, chunk + at, (size_t)got - at, &done);
        if (done < 0) return 0;
        if (!done) continue;
        if (broker_discord_check(from_game, r->op, r->body, r->len, pinned_id) != BROKER_DISCORD_PASS) return 0;
        if (!write_all(to, r->head, 8) || !write_all(to, r->body, r->len)) return 0;
        broker_discord_next(r);
    }
    return 1;
}
static int discord_open(int index) {
    int slot = -1;
    for (int i = 0; i < STREAMS_MAX && slot < 0; i++)
        if (streams[i].gfd < 0) slot = i;
    if (slot < 0) return -BROKER_E_BUSY;
    const int d = discord_connect(index);
    if (d < 0) return -BROKER_E_NONE;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) return close(d), -BROKER_E_FAILED;
    Stream *s = &streams[slot];
    s->from_game.body = (uint8_t *)malloc(BROKER_DISCORD_FRAME_MAX);
    s->from_discord.body = (uint8_t *)malloc(BROKER_DISCORD_FRAME_MAX);
    s->gfd = pair[0], s->dfd = d;
    /* (non-blocking both: a side that stops reading costs the broker at most write_all's 2 s, then its stream) */
    fcntl(pair[0], F_SETFL, fcntl(pair[0], F_GETFL) | O_NONBLOCK);
    fcntl(d, F_SETFL, fcntl(d, F_GETFL) | O_NONBLOCK);
    if (!s->from_game.body || !s->from_discord.body) return stream_close(s), close(pair[1]), -BROKER_E_FAILED;
    return pair[1];
}

BROKER_FN int open_thing(const uint8_t *what, size_t n) {
    char text[BROKER_URL_MAX + 1];
    if (!n || n > BROKER_URL_MAX || memchr(what, 0, n)) return BROKER_E_FRAME;
    memcpy(text, what, n);
    text[n] = 0;
    char target[PATH_MAX + 16];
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
        snprintf(target, sizeof target, "%s", real);
    }
    const int64_t t = now_ms();
    if (opened_at && t - opened_at < 1000) return BROKER_E_BUSY;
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
BROKER_FN int crash_send(int c, int fd) {
    struct stat st;
    char curl[64];
    const int have = fd >= 0 && fstat(fd, &st) == 0;
    const int allowed = broker_report_allowed(have && S_ISREG(st.st_mode), have ? (long long)st.st_size : 0, reports[0] != 0,
                                              job.pid > 0, sends);
    if (allowed != BROKER_OK) return allowed;
    if (!find_curl(curl, sizeof curl)) return BROKER_E_NONE;
    int out[2];
    if (pipe2(out, O_CLOEXEC)) return BROKER_E_FAILED;
    lseek(fd, 0, SEEK_SET);
    /* (as the crash window did: no redirect followed, at most 30 s, --disable first so no .curlrc of the player's adds a proxy,
       --insecure or an output of its own; the body and then the status on stdout) */
    char *argv[] = {curl, (char *)"--disable", (char *)"--silent", (char *)"--show-error", (char *)"--max-time", (char *)"25",
                    (char *)"--connect-timeout", (char *)"10", (char *)"--proto", (char *)"=https", (char *)"--header",
                    (char *)"Content-Type: application/json", (char *)"--user-agent", (char *)"longshot-crash-report",
                    (char *)"--data-binary", (char *)"@-", (char *)"--output", (char *)"-", (char *)"--write-out",
                    (char *)"\n@@status %{http_code}", reports, NULL};
    const pid_t pid = run(curl, argv, fd, out[1]);
    close(out[1]);
    if (pid <= 0) return close(out[0]), BROKER_E_FAILED;
    fcntl(out[0], F_SETFL, fcntl(out[0], F_GETFL) | O_NONBLOCK);
    sends++;
    job.pid = pid, job.out = out[0], job.channel = c, job.n = 0, job.until = now_ms() + 35000;
    job.buf = (char *)malloc(CURL_OUT_MAX);
    return -1;   /* (answered when curl is done) */
}
/* A performance summary (fd: a plain file of at most BROKER_PERF_MAX) posted to the stamp's perf_reports= address, as
   gpu/vk/perf_curl.cpp posts it unconfined: -1 started (answered when curl is done), else why not */
BROKER_FN int perf_send(int c, int fd) {
    struct stat st;
    char curl[64];
    Send *j = &jobs[JOB_PERF];
    const int have = fd >= 0 && fstat(fd, &st) == 0;
    const int allowed = broker_perf_allowed(have && S_ISREG(st.st_mode), have ? (long long)st.st_size : 0, perf_reports[0] != 0,
                                            j->pid > 0, perf_sends);
    if (allowed != BROKER_OK) return allowed;
    if (!find_curl(curl, sizeof curl)) return BROKER_E_NONE;
    int out[2];
    if (pipe2(out, O_CLOEXEC)) return BROKER_E_FAILED;
    lseek(fd, 0, SEEK_SET);
    char *argv[] = {curl, (char *)"--disable", (char *)"--silent", (char *)"--show-error", (char *)"--max-time", (char *)"8",
                    (char *)"--connect-timeout", (char *)"3", (char *)"--proto", (char *)"=https", (char *)"--header",
                    (char *)"Content-Type: application/json", (char *)"--user-agent", (char *)"longshot-perf",
                    (char *)"--data-binary", (char *)"@-", (char *)"--output", (char *)"/dev/null", (char *)"--write-out",
                    (char *)"\n@@status %{http_code}", perf_reports, NULL};
    const pid_t pid = run(curl, argv, fd, out[1]);
    close(out[1]);
    if (pid <= 0) return close(out[0]), BROKER_E_FAILED;
    fcntl(out[0], F_SETFL, fcntl(out[0], F_GETFL) | O_NONBLOCK);
    perf_sends++;
    j->pid = pid, j->out = out[0], j->channel = c, j->n = 0, j->until = now_ms() + 12000;
    j->buf = (char *)malloc(CURL_OUT_MAX);
    return -1;
}
/* a send's curl done (or out of time): its status (and for a crash report the answer's body) to the channel that asked */
static void send_done(Send *j, int timed_out) {
    if (!j->reaped) {
        if (timed_out) kill(j->pid, SIGKILL);
        waitpid(j->pid, NULL, 0);
    }
    size_t body = 0;
    const int status = !timed_out && j->buf ? broker_curl_status(j->buf, j->n, &body) : 0;
    if (j->channel >= 0) {
        uint8_t data[BROKER_PAYLOAD_MAX - 4];
        broker_put32(data, (uint32_t)status);
        if (j->type != BROKER_CRASH_SEND) body = 0;   /* (a summary's answer is the status alone) */
        if (body > sizeof data - 4) body = sizeof data - 4;
        if (body) memcpy(data + 4, j->buf, body);
        reply(j->channel, j->type, status ? BROKER_OK : BROKER_E_FAILED, data, 4 + body, -1);
    }
    close(j->out);
    free(j->buf);
    const uint16_t type = j->type;
    memset(j, 0, sizeof *j);
    j->out = j->channel = -1, j->type = type;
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

/* mods' network: the engine's loop on its channel, until the game closes it */
static void *net_thread(void *arg) {
    broker_net_serve((int)(intptr_t)arg);   /* (closes the channel) */
    __atomic_store_n(&net_serving, 0, __ATOMIC_RELEASE);
    return NULL;
}
/* a net channel for the game: its fd (the game's end, to send) or -BROKER_E_* */
BROKER_FN int net_channel(int c) {
    if (c != game_channel) return -BROKER_E_POLICY;   /* (the crash window's helper has no network to ask for) */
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
}

/* a process's parent, from /proc/<pid>/stat (the field after the name, which may hold spaces and parentheses): 0 unknown */
static int parent_from_proc(int pid, void *ctx) {
    (void)ctx;
    char path[48], text[512];
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    const char *close_paren = strrchr(text, ')');
    char state = 0;
    int parent = 0;
    if (!close_paren || sscanf(close_paren + 1, " %c %d", &state, &parent) != 2) return 0;
    return parent;
}
/* pid (the kernel's word for who asked) into a scope of its own, with the broker: only the game or a process it started, at
   most BROKER_SCOPES_MAX a run */
BROKER_FN int own_scope(int pid) {
    if (!broker_pid_in_tree(pid, game_pid, self_pid, parent_from_proc, NULL)) return BROKER_E_POLICY;
    static int done_for[BROKER_SCOPES_MAX], made;
    for (int i = 0; i < made; i++)
        if (done_for[i] == pid) return BROKER_OK;
    if (made >= BROKER_SCOPES_MAX) return BROKER_E_BUSY;
    done_for[made++] = pid;
    char unit[64], who[24], self[24];
    snprintf(unit, sizeof unit, "longshot-crash-%d.scope", pid);
    snprintf(who, sizeof who, "%d", pid), snprintf(self, sizeof self, "%ld", (long)getpid());
    /* (the user manager's StartTransientUnit, as the crash window's own_scope asks it; the broker joins the first one) */
    char *argv[24];
    int k = 0;
    static const char *const head[] = {"busctl", "--user", "--quiet", "call", "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
                                       "org.freedesktop.systemd1.Manager", "StartTransientUnit", "ssa(sv)a(sa(sv))"};
    for (size_t i = 0; i < sizeof head / sizeof *head; i++) argv[k++] = (char *)head[i];
    argv[k++] = unit, argv[k++] = (char *)"fail", argv[k++] = (char *)"2", argv[k++] = (char *)"PIDs", argv[k++] = (char *)"au";
    argv[k++] = (char *)(scoped_self ? "1" : "2"), argv[k++] = who;
    if (!scoped_self) argv[k++] = self;
    argv[k++] = (char *)"CollectMode", argv[k++] = (char *)"s", argv[k++] = (char *)"inactive-or-failed", argv[k++] = (char *)"0";
    argv[k] = NULL;
    scoped_self = 1;
    return run("busctl", argv, -1, -1) > 0 ? BROKER_OK : BROKER_E_FAILED;
}

static void serve(int i, uint8_t *buf) {
    const int c = channels[i];
    BrokerFrame f;
    int fd = -1, pid = 0;
    const int got = broker_recv(c, buf, BUF_CAP, 0, &f, &fd, &pid);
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
        broker_put32(back + 4, (1u << BROKER_HELLO) | (1u << BROKER_CHANNEL) | (1u << BROKER_DISCORD_OPEN) | (1u << BROKER_OPEN) |
                                   (1u << BROKER_CRASH_SEND) | (1u << BROKER_OWN_SCOPE) | (1u << BROKER_NET_CHANNEL) |
                                   (1u << BROKER_DBUS_PROXY) | (1u << BROKER_PERF_SEND) | (1u << BROKER_SAVE_DOWNLOAD));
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
    case BROKER_DISCORD_OPEN: {
        const int r = f.length == 1 && f.payload[0] <= 9 ? discord_open(f.payload[0]) : -BROKER_E_FRAME;
        reply(c, f.type, r >= 0 ? BROKER_OK : -r, NULL, 0, r >= 0 ? r : -1);
        if (r >= 0) close(r);
        break;
    }
    case BROKER_OPEN: reply(c, f.type, open_thing(f.payload, f.length), NULL, 0, -1); break;
    case BROKER_CRASH_SEND: {
        const int r = f.length ? BROKER_E_FRAME : crash_send(c, fd);
        if (r >= 0) reply(c, f.type, r, NULL, 0, -1);
        break;
    }
    case BROKER_OWN_SCOPE: reply(c, f.type, f.length ? BROKER_E_FRAME : own_scope(pid), NULL, 0, -1); break;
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
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%s", game_dir, leaves[i]);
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
    if (!hos_crash_stamp_address(stamp, "crash_reports", reports, sizeof reports)) reports[0] = 0;
    if (!hos_crash_stamp_address(stamp, "perf_reports", perf_reports, sizeof perf_reports)) perf_reports[0] = 0;
    if (hos_crash_stamp_address(stamp, "crash_issue", issue, sizeof issue)) {
        issue[strcspn(issue, "?#")] = 0;   /* (the issue's page and below; its query is the client's to add) */
        snprintf(issue_prefix, sizeof issue_prefix, "%s", issue);
    }
}

#ifdef HOS_BROKER_TEST
void hos_broker_test_setup(int game, const char *game_dir) {
    game_pid = game, opened_at = 0, sends = 0, game_channel = -1, perf_sends = 0, downloads = 0, saved_at = 0;
    read_policy(game_dir);
}
void hos_broker_test_open_again(void) { opened_at = 0, saved_at = 0; }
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
    game_pid = (int)getppid();   /* (the game started it: own_scope serves the game and what the game started) */
    self_pid = (int)getpid();
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < CHANNELS_MAX; i++) channels[i] = -1;
    for (int i = 0; i < STREAMS_MAX; i++) streams[i].gfd = streams[i].dfd = -1;
    for (int j = 0; j < JOBS; j++) jobs[j].out = jobs[j].channel = -1;
    fcntl(first, F_SETFD, FD_CLOEXEC);
    add_channel(first);
    game_channel = first;
    read_policy(argv[3]);
    static uint8_t buf[BUF_CAP];
    for (;;) {
        struct pollfd p[CHANNELS_MAX + 2 * STREAMS_MAX + JOBS];
        int who[CHANNELS_MAX + 2 * STREAMS_MAX + JOBS], n = 0, live = 0;
        for (int i = 0; i < CHANNELS_MAX; i++)
            if (channels[i] >= 0) p[n] = (struct pollfd){channels[i], POLLIN, 0}, who[n++] = i, live++;
        for (int i = 0; i < STREAMS_MAX; i++)
            if (streams[i].gfd >= 0) {
                p[n] = (struct pollfd){streams[i].gfd, POLLIN, 0}, who[n++] = 100 + 2 * i;
                p[n] = (struct pollfd){streams[i].dfd, POLLIN, 0}, who[n++] = 101 + 2 * i;
                live++;
            }
        for (int j = 0; j < JOBS; j++)
            if (jobs[j].pid > 0) p[n] = (struct pollfd){jobs[j].out, POLLIN, 0}, who[n++] = 1000 + j, live++;
        if (!live) break;   /* (the game and every child it gave a channel have gone) */
        const int r = poll(p, (nfds_t)n, 500);
        for (pid_t w; (w = waitpid(-1, NULL, WNOHANG)) > 0;)   /* (xdg-open and busctl reaped; curl's output is read to its end) */
            for (int j = 0; j < JOBS; j++)
                if (w == jobs[j].pid) jobs[j].reaped = 1;
        if (r < 0 && errno != EINTR) break;
        for (int k = 0; r > 0 && k < n; k++) {
            if (!p[k].revents) continue;
            if (who[k] < 100) {
                if (channels[who[k]] == p[k].fd) serve(who[k], buf);
            } else if (who[k] < 1000) {
                Stream *s = &streams[(who[k] - 100) / 2];
                if (s->gfd >= 0 && !stream_pump(s, who[k] % 2 == 0)) stream_close(s);
            } else if (jobs[who[k] - 1000].out >= 0) {
                Send *j = &jobs[who[k] - 1000];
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
        for (int j = 0; j < JOBS; j++)
            if (jobs[j].pid > 0 && now_ms() > jobs[j].until) send_done(&jobs[j], 1);
    }
    return 0;
}
#else
/* (Windows) no broker yet: the game is not confined there (host/sandbox_windows.c), and does these things itself */
int hos_broker_launch(const char *dir) { (void)dir; return 0; }
int hos_broker_main(int argc, char **argv) { (void)argc, (void)argv; return -1; }
int hos_broker_running(void) { return 0; }
int hos_broker_adopted(void) { return 0; }
int hos_broker_from_env(void) { return -1; }
int hos_broker_child_channel(void) { return -1; }
char **hos_broker_exec_env(char **envp) { return envp; }
int hos_broker_discord_open(int index) { (void)index; return -1; }
int hos_broker_open(const char *what) { (void)what; return -1; }
int hos_broker_crash_send(const char *path, char **body) { (void)path; if (body) *body = 0; return -1; }
int hos_broker_own_scope(void) { return -1; }
int hos_broker_net_channel(void) { return -1; }
int hos_broker_dbus_proxy(char *out, size_t cap) { (void)out, (void)cap; return -1; }
int hos_broker_perf_send(const char *path) { (void)path; return -1; }
int hos_broker_save_download(const char *name, const void *data, size_t size, int show, char *dir, size_t cap, int *where) {
    (void)name, (void)data, (void)size, (void)show;
    if (dir && cap) dir[0] = 0;
    if (where) *where = 0;
    return -1;
}
#endif
