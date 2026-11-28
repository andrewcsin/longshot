/* (longshot) The broker's filter of the session bus (docs/dev/reference/sandbox.md#the-session-bus): a socket the broker owns,
   which the confined game is pointed at (DBUS_SESSION_BUS_ADDRESS, set by host/sandbox_linux.c before the sandbox), and a
   thread of the broker's that relays a short list of calls from it to the real session bus and their replies back. The
   format, the list and the authentication are host/dbus_proxy.h's; this file is the sockets and the loop.

   Each connection of the game's gets one of the broker's own to the bus (authenticated as the broker's user, EXTERNAL),
   made when the game connects. The game's messages are read whole and parsed before anything is sent on: a call the list
   has goes to the bus as it came, any other is answered AccessDenied here, and a message that breaks the format, or a first
   call that is not Hello, ends the connection. From the bus only the replies to the calls let through come back. At most
   DBP_CLIENTS connections at once. Linux only: on Windows the game is not confined and has no use for it. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "broker_dbus.h"

#ifdef __linux__
#include "dbus_proxy.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define DBP_CLIENTS 4
#define DBP_IO_WAIT_MS 2000

typedef struct {
    int g, b;                 /* the game's connection, the broker's to the bus; -1 none */
    DbpAuth auth;
    DbpState st;
    uint8_t *gin, *bin;       /* what came and is not whole yet: from the game, from the bus (DBP_MSG_MAX each) */
    size_t gn, bn;
    uint32_t serial;          /* the filter's own messages' serials (its errors) */
} Client;

static Client clients[DBP_CLIENTS];
static int listener = -1;
static char sock_path[108], sock_dir[108];
static char bus_path[108];
static int bus_abstract;
static pthread_mutex_t start_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

/* all of p written, waiting at most DBP_IO_WAIT_MS for a side that is slow to read: 1 written */
static int put_all(int fd, const void *p, size_t n) {
    const uint8_t *s = (const uint8_t *)p;
    while (n) {
        const ssize_t w = send(fd, s, n, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd q = {fd, POLLOUT, 0};
            if (poll(&q, 1, DBP_IO_WAIT_MS) <= 0) return 0;
            continue;
        }
        if (w <= 0) return 0;
        s += w, n -= (size_t)w;
    }
    return 1;
}
/* one line from the bus while the broker authenticates (ending "\r\n", the "\r\n" left out): its length, -1 none in time */
static int get_line(int fd, char *line, size_t cap) {
    size_t n = 0;
    const uint64_t until = ms_now() + DBP_IO_WAIT_MS;
    while (n + 1 < cap) {
        struct pollfd q = {fd, POLLIN, 0};
        const uint64_t now = ms_now();
        if (now >= until || poll(&q, 1, (int)(until - now)) <= 0) return -1;
        char c;
        const ssize_t r = recv(fd, &c, 1, MSG_DONTWAIT);
        if (r < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (r <= 0) return -1;
        if (c == '\n') {
            if (!n || line[n - 1] != '\r') return -1;
            line[--n] = 0;
            return (int)n;
        }
        line[n++] = c;
    }
    return -1;
}
/* the broker's own connection to the session bus, authenticated (EXTERNAL, this user) and begun: its fd and the bus's guid */
static int bus_connect(char guid[33]) {
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    const size_t k = strlen(bus_path);
    if (k + 1 + (size_t)bus_abstract > sizeof a.sun_path) return -1;
    memcpy(a.sun_path + bus_abstract, bus_path, k);
    const socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + k + (size_t)bus_abstract + (bus_abstract ? 0 : 1));
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&a, len)) return close(fd), -1;
    char hello[64], uid[16], hex[40] = "";
    snprintf(uid, sizeof uid, "%u", (unsigned)getuid());
    for (size_t i = 0; uid[i]; i++) snprintf(hex + 2 * i, sizeof hex - 2 * i, "%02x", (unsigned char)uid[i]);
    const int n = snprintf(hello, sizeof hello, "%cAUTH EXTERNAL %s\r\n", 0, hex);
    char line[DBP_LINE_MAX];
    const int got = put_all(fd, hello, (size_t)n) ? get_line(fd, line, sizeof line) : -1;
    if (got < 0 || !dbp_auth_ok_line(line, (size_t)got, guid) || !put_all(fd, "BEGIN\r\n", 7)) return close(fd), -1;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    return fd;
}

static void client_close(Client *c) {
    if (c->g >= 0) close(c->g);
    if (c->b >= 0) close(c->b);
    free(c->gin), free(c->bin);
    memset(c, 0, sizeof *c);
    c->g = c->b = -1;
}

static void client_accept(void) {
    const int g = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (g < 0) return;
    struct ucred who;
    socklen_t wl = sizeof who;
    Client *c = NULL;
    for (int i = 0; i < DBP_CLIENTS && !c; i++)
        if (clients[i].g < 0) c = &clients[i];
    /* (only this user's processes: the socket's folder is this user's alone, and the kernel says who connected) */
    if (!c || getsockopt(g, SOL_SOCKET, SO_PEERCRED, &who, &wl) || who.uid != getuid()) {
        close(g);
        return;
    }
    memset(c, 0, sizeof *c);
    c->g = g, c->b = -1;
    c->auth.uid = (unsigned)getuid();
    c->st.pid = (int)who.pid;
    c->gin = (uint8_t *)malloc(DBP_MSG_MAX);
    c->bin = (uint8_t *)malloc(DBP_MSG_MAX);
    c->b = c->gin && c->bin ? bus_connect(c->auth.guid) : -1;
    if (c->b < 0) client_close(c);   /* (no bus: the game's library sees the connection end, and goes on without) */
}

/* the game's messages that are whole: let through, answered, or the end. 0 when the connection is to close */
static int from_game(Client *c) {
    for (;;) {
        size_t total = 0;
        const int r = dbp_msg_size(c->gin, c->gn, &total);
        if (r == DBP_NEED) return 1;
        if (r != DBP_OK) return 0;
        DbpMsg m;
        if (dbp_msg_parse(c->gin, total, &m) != DBP_OK) return 0;
        const char *why = "";
        const int d = dbp_from_game(&c->st, &m, ms_now(), &why);
        if (d == DBP_BREAK) return 0;
        if (d == DBP_FORWARD && !put_all(c->b, c->gin, total)) return 0;
        if (d == DBP_DENY && !(m.flags & DBP_NO_REPLY)) {
            uint8_t err[512];
            if (!++c->serial) c->serial = 1;
            const size_t k = dbp_error_reply(err, sizeof err, c->serial, m.serial, NULL, "org.freedesktop.DBus.Error.AccessDenied",
                                             "Longshot's sandbox lets this call through to the session bus only from its list");
            if (!k || !put_all(c->g, err, k)) return 0;
        }
        memmove(c->gin, c->gin + total, c->gn - total);
        c->gn -= total;
    }
}
static int from_bus(Client *c) {
    for (;;) {
        size_t total = 0;
        const int r = dbp_msg_size(c->bin, c->bn, &total);
        if (r == DBP_NEED) return 1;
        if (r != DBP_OK) return 0;
        DbpMsg m;
        if (dbp_msg_parse(c->bin, total, &m) != DBP_OK) return 0;
        if (dbp_from_bus(&c->st, &m) == DBP_FORWARD && !put_all(c->g, c->bin, total)) return 0;
        memmove(c->bin, c->bin + total, c->bn - total);
        c->bn -= total;
    }
}
/* bytes from one side: 0 when the connection is to close */
static int pump(Client *c, int game) {
    uint8_t *buf = game ? c->gin : c->bin;
    size_t *n = game ? &c->gn : &c->bn;
    if (*n >= DBP_MSG_MAX) return 0;   /* (a message that is not whole and cannot grow: over the size) */
    const ssize_t got = recv(game ? c->g : c->b, buf + *n, DBP_MSG_MAX - *n, MSG_DONTWAIT);
    if (got < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    if (got == 0) return 0;
    *n += (size_t)got;
    if (!game) return from_bus(c);
    if (c->auth.state != DBP_AUTH_BEGUN) {
        char out[512];
        size_t out_n = 0;
        const size_t used = dbp_auth_feed(&c->auth, buf, *n, out, sizeof out, &out_n);
        if (out_n && !put_all(c->g, out, out_n)) return 0;
        if (c->auth.state == DBP_AUTH_FAILED) return 0;
        memmove(buf, buf + used, *n - used);
        *n -= used;
        if (c->auth.state != DBP_AUTH_BEGUN) return 1;
    }
    return from_game(c);
}

static void *proxy_main(void *arg) {
    (void)arg;
    for (;;) {
        struct pollfd p[1 + 2 * DBP_CLIENTS];
        int who[1 + 2 * DBP_CLIENTS], n = 0;
        p[n] = (struct pollfd){listener, POLLIN, 0}, who[n++] = -1;
        for (int i = 0; i < DBP_CLIENTS; i++)
            if (clients[i].g >= 0) {
                p[n] = (struct pollfd){clients[i].g, POLLIN, 0}, who[n++] = 2 * i;
                if (clients[i].auth.state == DBP_AUTH_BEGUN) p[n] = (struct pollfd){clients[i].b, POLLIN, 0}, who[n++] = 2 * i + 1;
            }
        if (poll(p, (nfds_t)n, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int k = 0; k < n; k++) {
            if (!p[k].revents) continue;
            if (who[k] < 0) {
                client_accept();
                continue;
            }
            Client *c = &clients[who[k] / 2];
            if (c->g >= 0 && !pump(c, who[k] % 2 == 0)) client_close(c);
        }
    }
    return NULL;
}

static int dir_given;   /* (sock_dir is the builder's LONGSHOT_BUS_DIR: kept, the builder removes it) */
static void proxy_cleanup(void) {
    if (sock_path[0]) unlink(sock_path);
    if (sock_dir[0] && !dir_given) rmdir(sock_dir);
}
/* (the builder that confined the game named the folder, made 0700 before its Landlock rule, which names that folder:
   LONGSHOT_BUS_DIR, a whole path, a folder of this user's. 1 taken into sock_dir and sock_path) */
static int builder_dir(void) {
    const char *d = getenv("LONGSHOT_BUS_DIR");
    struct stat st;
    if (!d || d[0] != '/' || lstat(d, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) return 0;
    if (snprintf(sock_dir, sizeof sock_dir, "%s", d) >= (int)sizeof sock_dir ||
        snprintf(sock_path, sizeof sock_path, "%s/bus", d) >= (int)sizeof sock_path)
        return sock_dir[0] = sock_path[0] = 0, 0;
    unlink(sock_path);
    return dir_given = 1;
}

int hos_broker_dbus_start(char *out, size_t cap) {
    pthread_mutex_lock(&start_lock);
    int ok = listener >= 0;
    if (!ok && dbp_bus_address(getenv("DBUS_SESSION_BUS_ADDRESS"), bus_path, sizeof bus_path, &bus_abstract)) {
        const char *run = getenv("XDG_RUNTIME_DIR");
        struct stat st;
        /* (a folder of the broker's own in the user's runtime folder, 0700: only this user reaches the socket) */
        const int given = builder_dir();
        if (given || (run && run[0] == '/' && stat(run, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() &&
            snprintf(sock_dir, sizeof sock_dir, "%s/longshot-bus-%ld", run, (long)getpid()) < (int)sizeof sock_dir &&
            snprintf(sock_path, sizeof sock_path, "%s/bus", sock_dir) < (int)sizeof sock_path)) {
            if (!given) unlink(sock_path), rmdir(sock_dir);   /* (a broker of the same pid before a reboot left it) */
            const int fd = given || mkdir(sock_dir, 0700) == 0 ? socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0) : -1;
            struct sockaddr_un a;
            memset(&a, 0, sizeof a);
            a.sun_family = AF_UNIX;
            memcpy(a.sun_path, sock_path, strlen(sock_path) + 1);
            pthread_t t;
            pthread_attr_t at;
            if (fd >= 0 && !bind(fd, (struct sockaddr *)&a, sizeof a) && !listen(fd, 4)) {
                for (int i = 0; i < DBP_CLIENTS; i++) clients[i].g = clients[i].b = -1;
                listener = fd;
                pthread_attr_init(&at);
                pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
                ok = pthread_create(&t, &at, proxy_main, NULL) == 0;
                pthread_attr_destroy(&at);
                if (ok) atexit(proxy_cleanup);
                else close(fd), listener = -1;
            } else if (fd >= 0) {
                close(fd);
            }
            if (!ok) proxy_cleanup(), sock_path[0] = sock_dir[0] = 0;
        }
    }
    if (ok && out && snprintf(out, cap, "%s", sock_path) >= (int)cap) ok = 0;
    pthread_mutex_unlock(&start_lock);
    return ok;
}
#else
int hos_broker_dbus_start(char *out, size_t cap) {
    (void)out, (void)cap;
    return 0;
}
#endif
