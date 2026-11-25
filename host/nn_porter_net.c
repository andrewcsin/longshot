/* (longshot) Zelda Notes: the game's network layer, pointed at a Zelda Notes ("Porter") server the player chooses and
   nowhere else. Nothing is encrypted: gRPC is plain HTTP/2 and the uploads are plain HTTP.

   Off unless LONGSHOT_PORTER_HOST is set (the environment or longshot_env.txt): the server's IPv4 address or name,
   looked up once at start. LONGSHOT_PORTER_PORT_SERVICE is the gRPC port (default 6677), LONGSHOT_PORTER_PORT_REPORT
   the play reports and uploads (HTTP, default 6678). Off, every function here answers as the import stubs did (0, or an
   offline console's failure): gRPC starts on the Porter thread even offline.

   On:
   - nifm says the network is up; nn::account (nn_applet.c) gives a network service account and an id token.
   - Every name the game resolves goes to the server; connect refuses any other address and port.
   - NPLN builds its gRPC channels without TLS (game_online_start, game/oot_npln.c).
   - nnssl* (libcurl's TLS, the uploads) passes the bytes through unchanged.
   - Play reports (nn::prepo, nn_applet.c) are posted to http://<ip>:<report port>/prepo.

   Sockets are the host's (Winsock, or BSD sockets on Linux) behind a table of guest descriptors, in Horizon's BSD
   layout: sockaddr with a length byte, Linux errno numbers in the game's own errno. */
#include "hos.h"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <ntsecapi.h>   /* (RtlGenRandom) */
#else
#include <windows.h>    /* (host/posix's: the locks, the threads, the Interlocked calls) */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "game_call.h"       /* (game_call: the guest's __errno_location) */
#include "../game/game.h"   /* (game_online_start) */
#include "../gpu/vk/compat/longshot_env.h"   /* (env_int) */

void hos_system_event_init(uint64_t key, int autoclear);   /* nn_os_sync.c */
void hos_system_event_signal(uint64_t key);
extern const uint64_t hos_entry_errno_location;           /* (gen/image.c: the guest's __errno_location) */

/* The guest's errno (Linux numbers) */
enum { G_EINTR = 4, G_EIO = 5, G_EBADF = 9, G_EAGAIN = 11, G_ENOMEM = 12, G_EFAULT = 14, G_EINVAL = 22, G_EMFILE = 24,
       G_EPIPE = 32, G_ENOTSOCK = 88, G_EMSGSIZE = 90, G_EPROTONOSUPPORT = 93, G_EOPNOTSUPP = 95,
       G_EAFNOSUPPORT = 97, G_EADDRINUSE = 98, G_EADDRNOTAVAIL = 99, G_ENETDOWN = 100, G_ENETUNREACH = 101,
       G_ECONNABORTED = 103, G_ECONNRESET = 104, G_EISCONN = 106, G_ENOTCONN = 107, G_ETIMEDOUT = 110,
       G_ECONNREFUSED = 111, G_EHOSTUNREACH = 113, G_EALREADY = 114, G_EINPROGRESS = 115 };

/* The host's sockets, the same calls on both platforms */
#ifdef _WIN32
typedef WSAPOLLFD PollFd;
typedef WSABUF IoBuf;
#define IOBUF(p, n) ((WSABUF){(ULONG)(n), (char *)(p)})
#define IOBUF_PTR(b) ((b).buf)
#define IOBUF_LEN(b) ((b).len)
#define P_IN POLLRDNORM
#define P_OUT POLLWRNORM
#define sock_poll(p, n, ms) WSAPoll((p), (ULONG)(n), (ms))
#define SEND_FLAGS 0
/* a host error number as the guest's */
static int guest_errno(int w) {
    switch (w) {
    case WSAEWOULDBLOCK: return G_EAGAIN;
    case WSAEINPROGRESS: return G_EINPROGRESS;
    case WSAEALREADY: return G_EALREADY;
    case WSAECONNREFUSED: return G_ECONNREFUSED;
    case WSAECONNRESET: return G_ECONNRESET;
    case WSAECONNABORTED: return G_ECONNABORTED;
    case WSAENOTCONN: return G_ENOTCONN;
    case WSAEISCONN: return G_EISCONN;
    case WSAETIMEDOUT: return G_ETIMEDOUT;
    case WSAEINTR: return G_EINTR;
    case WSAEINVAL: return G_EINVAL;
    case WSAENOTSOCK: return G_ENOTSOCK;
    case WSAEMSGSIZE: return G_EMSGSIZE;
    case WSAENETUNREACH: return G_ENETUNREACH;
    case WSAEHOSTUNREACH: return G_EHOSTUNREACH;
    case WSAEADDRINUSE: return G_EADDRINUSE;
    case WSAEADDRNOTAVAIL: return G_EADDRNOTAVAIL;
    case WSAESHUTDOWN: return G_EPIPE;
    case WSAENOBUFS: return G_ENOMEM;
    case WSAEMFILE: return G_EMFILE;
    case WSAEFAULT: return G_EFAULT;
    case WSAENETDOWN: return G_ENETDOWN;
    default: return G_EIO;
    }
}
static int net_errno(void) { return guest_errno(WSAGetLastError()); }
static void sock_nonblock(SOCKET s, int on) { u_long v = (u_long)on; ioctlsocket(s, FIONBIO, &v); }
static void sock_timeouts(SOCKET s, int ms) {
    const DWORD v = (DWORD)ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&v, sizeof v);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&v, sizeof v);
}
static int net_start(void) { WSADATA wsa; return WSAStartup(MAKEWORD(2, 2), &wsa) == 0; }
/* send or receive over the buffers: the byte count, or -1 */
static int64_t sock_vio(SOCKET s, IoBuf *b, int nb, int peek, int out) {
    DWORD n = 0, fl = peek ? MSG_PEEK : 0;
    const int r = out ? WSASend(s, b, (DWORD)nb, &n, 0, NULL, NULL) : WSARecv(s, b, (DWORD)nb, &n, &fl, NULL, NULL);
    return r ? -1 : (int64_t)n;
}
static void random_bytes(void *p, uint64_t n) {
    for (uint64_t off = 0; off < n;) {
        const ULONG k = (ULONG)(n - off > 0x10000000 ? 0x10000000 : n - off);
        RtlGenRandom((char *)p + off, k);
        off += k;
    }
}
#else
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#define closesocket close
typedef struct pollfd PollFd;
typedef struct iovec IoBuf;
#define IOBUF(p, n) ((struct iovec){(void *)(p), (size_t)(n)})
#define IOBUF_PTR(b) ((char *)(b).iov_base)
#define IOBUF_LEN(b) ((b).iov_len)
#define P_IN POLLIN
#define P_OUT POLLOUT
#define sock_poll(p, n, ms) poll((p), (nfds_t)(n), (ms))
#define SEND_FLAGS MSG_NOSIGNAL   /* (a closed peer: EPIPE, not SIGPIPE) */
static int guest_errno(int e) { return e; }   /* (Linux's numbers are the guest's) */
static int net_errno(void) { return errno; }
static void sock_nonblock(SOCKET s, int on) {
    const int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, on ? fl | O_NONBLOCK : fl & ~O_NONBLOCK);
}
static void sock_timeouts(SOCKET s, int ms) {
    const struct timeval v = {ms / 1000, (ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &v, sizeof v);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &v, sizeof v);
}
static int net_start(void) { return 1; }
static int64_t sock_vio(SOCKET s, IoBuf *b, int nb, int peek, int out) {
    struct msghdr m = {0};
    m.msg_iov = b, m.msg_iovlen = (size_t)nb;
    return out ? sendmsg(s, &m, SEND_FLAGS) : recvmsg(s, &m, peek ? MSG_PEEK : 0);
}
static void random_bytes(void *p, uint64_t n) {
    for (uint64_t off = 0; off < n;) {
        const ssize_t k = getrandom((char *)p + off, (size_t)(n - off > 0x10000000 ? 0x10000000 : n - off), 0);
        if (k > 0) off += (uint64_t)k;
        else if (k < 0 && errno != EINTR) return;
    }
}
#endif
static int would_block(void) { return net_errno() == G_EAGAIN; }

/* fn run once, by the first caller; the others wait for it */
static SRWLOCK once_lock = SRWLOCK_INIT;
static void run_once(volatile LONG *done, void (*fn)(void)) {
    if (InterlockedCompareExchange(done, 0, 0)) return;
    AcquireSRWLockExclusive(&once_lock);
    if (!*done) fn(), InterlockedExchange(done, 1);
    ReleaseSRWLockExclusive(&once_lock);
}

/* Configuration, read once */
static volatile LONG cfg_done;
static int cfg_on;
static struct in_addr cfg_ip;
static uint16_t cfg_port, cfg_report_port;
static char cfg_ip_text[INET_ADDRSTRLEN];

/* The port in environment variable name, def when unset; -1 when it is not a port */
static int env_port(const char *name, int def) {
    const char *s = getenv(name);
    size_t digits = s ? strspn(s, "0123456789") : 0;
    const int v = env_int(name, def);
    if ((s && *s && (!digits || s[digits] || digits > 5)) || v <= 0 || v > 65535) {   /* (a plain decimal number only) */
        hos_log_at(HOS_LOG_WARN, "porter: %s=%s: not a port (1-65535); the network stays off", name, s);
        return -1;
    }
    return v;
}

static void cfg_init(void) {
    const char *host = getenv("LONGSHOT_PORTER_HOST");
    if (!host || !*host) return;
    const int port = env_port("LONGSHOT_PORTER_PORT_SERVICE", 6677);
    const int report_port = env_port("LONGSHOT_PORTER_PORT_REPORT", 6678);
    if (port < 0 || report_port < 0) return;
    if (!net_start()) { hos_log_at(HOS_LOG_WARN, "porter: the sockets did not start; the network stays off"); return; }
    if (inet_pton(AF_INET, host, &cfg_ip) != 1) {   /* (a name: its first IPv4 address, for the whole run) */
        struct addrinfo hints = {0}, *ai = NULL;
        hints.ai_family = AF_INET, hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host, NULL, &hints, &ai) || !ai) {
            hos_log_at(HOS_LOG_WARN, "porter: LONGSHOT_PORTER_HOST=%s has no IPv4 address; the network stays off", host);
            return;
        }
        cfg_ip = ((struct sockaddr_in *)ai->ai_addr)->sin_addr;
        freeaddrinfo(ai);
    }
    cfg_port = (uint16_t)port;
    cfg_report_port = (uint16_t)report_port;
    cfg_on = 1;
    inet_ntop(AF_INET, &cfg_ip, cfg_ip_text, sizeof cfg_ip_text);
    hos_log("porter: on: every connection goes to %s (%s):%d, play reports and uploads to port %d; not encrypted",
            host, cfg_ip_text, port, report_port);
}
int porter_on(void) {
    run_once(&cfg_done, cfg_init);
    return cfg_on;
}

static void set_errno(Ctx *c, int e) {
    static int told;
    if (!hos_entry_errno_location) {
        if (!told++) hos_log_at(HOS_LOG_WARN, "porter: the guest's __errno_location is unknown: errno is not set");
        return;
    }
    uint64_t p = 0;
    if (game_call(c, hos_entry_errno_location, 0, 0, NULL, &p) && hos_guest_range(p, 4)) G32(p) = (uint32_t)e;
}
static int get_errno(Ctx *c) {
    uint64_t p = 0;
    if (!hos_entry_errno_location || !game_call(c, hos_entry_errno_location, 0, 0, NULL, &p)) return 0;
    return hos_guest_range(p, 4) ? (int)G32(p) : 0;
}
/* a failed call: errno set, -1 returned */
static void fail(Ctx *c, int e) {
    set_errno(c, e);
    RET((uint64_t)(int64_t)-1);
}

/* Guest descriptors: sockets and eventfds */
#define NFD 256
#define FD_BASE 3
enum { K_FREE, K_SOCK, K_EVENT };
typedef struct {
    int kind, nonblock;
    SOCKET s;                 /* K_SOCK: the socket; K_EVENT: the read end of its wake-up pair */
    SOCKET w;                 /* K_EVENT: the write end */
    volatile LONG64 count;    /* K_EVENT: the counter */
    uint64_t ssl;             /* K_SOCK: the nnsslConnection (its guest address) given this socket, or 0 */
} Fd;
static Fd fds[NFD];
static SRWLOCK fd_lock = SRWLOCK_INIT;

static int fd_new(int kind, SOCKET s, SOCKET w, int nonblock) {
    AcquireSRWLockExclusive(&fd_lock);
    for (int i = 0; i < NFD; i++)
        if (fds[i].kind == K_FREE) {
            fds[i].kind = kind, fds[i].s = s, fds[i].w = w, fds[i].nonblock = nonblock, fds[i].count = 0, fds[i].ssl = 0;
            ReleaseSRWLockExclusive(&fd_lock);
            return i + FD_BASE;
        }
    ReleaseSRWLockExclusive(&fd_lock);
    return -1;
}
static Fd *fd_get(int fd, int kind) {
    const int i = fd - FD_BASE;
    if (i < 0 || i >= NFD || fds[i].kind == K_FREE || (kind && fds[i].kind != kind)) return NULL;
    return &fds[i];
}

/* a connected loopback TCP pair, so Poll can wait on an eventfd with the sockets */
static int loop_pair(SOCKET *r, SOCKET *w) {
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in a = {0};
    socklen_t len = sizeof a;
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    *r = *w = INVALID_SOCKET;
    if (l == INVALID_SOCKET) return 0;
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 1) || getsockname(l, (struct sockaddr *)&a, &len)) goto bad;
    *w = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (*w == INVALID_SOCKET || connect(*w, (struct sockaddr *)&a, sizeof a)) goto bad;
    *r = accept(l, NULL, NULL);
    if (*r == INVALID_SOCKET) goto bad;
    closesocket(l);
    sock_nonblock(*r, 1);
    int nd = 1;
    setsockopt(*w, IPPROTO_TCP, TCP_NODELAY, (const char *)&nd, sizeof nd);
    return 1;
bad:
    closesocket(l);
    if (*w != INVALID_SOCKET) closesocket(*w);
    *w = INVALID_SOCKET;
    return 0;
}

/* Guest sockaddr (BSD: len, family, port, address) */
static int read_sockaddr(uint64_t ga, uint32_t len, struct sockaddr_in *out) {
    const uint8_t *p = ga ? hos_guest_range(ga, 16) : NULL;
    if (!p || len < 8 || p[1] != 2) return 0;
    memset(out, 0, sizeof *out);
    out->sin_family = AF_INET;
    memcpy(&out->sin_port, p + 2, 2);
    memcpy(&out->sin_addr, p + 4, 4);
    return 1;
}
static void write_sockaddr(uint64_t ga, uint64_t glen, const struct sockaddr_in *a) {
    if (!ga || !hos_guest_range(ga, 16)) return;
    uint8_t b[16] = {16, 2};
    memcpy(b + 2, &a->sin_port, 2);
    memcpy(b + 4, &a->sin_addr, 4);
    uint32_t cap = glen && hos_guest_range(glen, 4) ? G32(glen) : 16;
    hos_guest_copy(ga, b, cap < 16 ? cap : 16);
    if (glen && hos_guest_range(glen, 4)) G32(glen) = 16;
}
/* the server's address, on its service port or its report port (where the uploads go) */
static int is_server(const struct sockaddr_in *a) {
    const uint16_t p = ntohs(a->sin_port);
    return a->sin_addr.s_addr == cfg_ip.s_addr && (p == cfg_port || p == cfg_report_port);
}

/* nnsocket*: TCP over IPv4 only (IPv6 is refused, so gRPC takes IPv4) */
HLE(nnsocketSocket) {
    const int fam = (int)ARG(0), type = (int)ARG(1);
    if (!porter_on()) { fail(c, G_ENETDOWN); return; }
    if (fam != 2) { fail(c, G_EAFNOSUPPORT); return; }
    if ((type & 0xF) != 1) { hos_log("porter: socket type %#x refused (TCP only)", type); fail(c, G_EPROTONOSUPPORT); return; }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) { fail(c, net_errno()); return; }
    const int nonblock = (type & 0x20000000) != 0;   /* (SOCK_NONBLOCK) */
    if (nonblock) sock_nonblock(s, 1);
    const int fd = fd_new(K_SOCK, s, INVALID_SOCKET, nonblock);
    if (fd < 0) { closesocket(s); fail(c, G_EMFILE); return; }
    RET(fd);
}

HLE(nnsocketConnect) {
    const int fd = (int)ARG(0);
    struct sockaddr_in a;
    Fd *f = fd_get(fd, K_SOCK);
    if (!f) { fail(c, G_EBADF); return; }
    if (!read_sockaddr(ARG(1), (uint32_t)ARG(2), &a)) { fail(c, G_EAFNOSUPPORT); return; }
    char ip[32];
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
    if (!is_server(&a)) {
        hos_log("porter: connect to %s:%u refused (not the server)", ip, ntohs(a.sin_port));
        fail(c, G_ECONNREFUSED);
        return;
    }
    hos_log("porter: connect fd %d to %s:%u", fd, ip, ntohs(a.sin_port));
    const int away = f->nonblock ? 0 : hos_vcore_away();
    const int r = connect(f->s, (struct sockaddr *)&a, sizeof a);
    int e = r ? net_errno() : 0;
    if (away) hos_vcore_back();
#ifdef _WIN32
    if (e == G_EAGAIN) e = G_EINPROGRESS;   /* (Winsock's "would block" is BSD's "in progress") */
#endif
    if (r) { fail(c, e); return; }
    RET(0);
}

HLE(nnsocketClose) {
    const int fd = (int)ARG(0);
    if (!porter_on()) { RET(0); return; }   /* (off: gRPC closes the stubbed EventFd's 0; a quiet success) */
    AcquireSRWLockExclusive(&fd_lock);
    Fd *f = fd_get(fd, 0);
    if (f) {
        closesocket(f->s);
        if (f->kind == K_EVENT) closesocket(f->w);
        f->kind = K_FREE;
    }
    ReleaseSRWLockExclusive(&fd_lock);
    if (!f) { fail(c, G_EBADF); return; }
    RET(0);
}

HLE(nnsocketShutdown) {
    Fd *f = fd_get((int)ARG(0), K_SOCK);
    if (!f) { fail(c, G_EBADF); return; }
    if (shutdown(f->s, (int)ARG(1))) { fail(c, net_errno()); return; }   /* (0, 1, 2 on every side) */
    RET(0);
}

/* Fcntl(fd, cmd, arg): F_GETFL 3 (O_RDWR 2 | O_NONBLOCK 0x800), F_SETFL 4; the rest succeed */
HLE(nnsocketFcntl) {
    Fd *f = fd_get((int)ARG(0), 0);
    const int cmd = (int)ARG(1), arg = (int)ARG(2);
    if (!f) { fail(c, G_EBADF); return; }
    if (cmd == 3) { RET(2 | (f->nonblock ? 0x800 : 0)); return; }
    if (cmd == 4) {
        f->nonblock = (arg & 0x800) != 0;
        if (f->kind == K_SOCK) sock_nonblock(f->s, f->nonblock);
    }
    RET(0);
}

/* The host's level and option for the guest's (BSD numbers: SOL_SOCKET 0xffff, SO_REUSEADDR 4, SO_KEEPALIVE 8,
   SO_SNDBUF 0x1001, SO_RCVBUF 0x1002; TCP_NODELAY), 0 for an option set unapplied (SO_LINGER 0x80 too: BSD's
   {int, int} is Winsock's {u_short, u_short}) */
static int host_opt(int level, int opt, int *hl, int *ho) {
    if (level == 6 && opt == 1) { *hl = IPPROTO_TCP, *ho = TCP_NODELAY; return 1; }
    if (level != 0xFFFF) return 0;
    *hl = SOL_SOCKET;
    switch (opt) {
    case 4: *ho = SO_REUSEADDR; return 1;
    case 8: *ho = SO_KEEPALIVE; return 1;
    case 0x1001: *ho = SO_SNDBUF; return 1;
    case 0x1002: *ho = SO_RCVBUF; return 1;
    default: return 0;
    }
}
static void set_sock_opt(Ctx *c) {
    Fd *f = fd_get((int)ARG(0), K_SOCK);
    const int level = (int)ARG(1), opt = (int)ARG(2);
    const uint32_t len = (uint32_t)ARG(4);
    int hl, ho;
    if (!f) { fail(c, G_EBADF); return; }
    if (host_opt(level, opt, &hl, &ho) && ARG(3) && hos_guest_range(ARG(3), len))
        setsockopt(f->s, hl, ho, (const char *)GP(ARG(3)), (socklen_t)len);
    RET(0);
}
HLE(nnsocketSetSockOpt) { set_sock_opt(c); }
HLE(_ZN2nn6socket10SetSockOptEiNS0_5LevelENS0_6OptionEPKvj) { set_sock_opt(c); }

HLE(nnsocketGetSockOpt) {
    Fd *f = fd_get((int)ARG(0), K_SOCK);
    const int level = (int)ARG(1), opt = (int)ARG(2);
    const uint64_t val = ARG(3), plen = ARG(4);
    int hl, ho;
    if (!f) { fail(c, G_EBADF); return; }
    if (!val || !plen || !hos_guest_range(plen, 4) || G32(plen) < 4 || !hos_guest_range(val, 4)) { fail(c, G_EINVAL); return; }
    int v = 0;
    socklen_t vl = sizeof v;
    if (level == 0xFFFF && opt == 0x1007) {   /* SO_ERROR */
        getsockopt(f->s, SOL_SOCKET, SO_ERROR, (char *)&v, &vl);
        v = v ? guest_errno(v) : 0;
    } else if (level == 0xFFFF && opt == 0x1008) {
        v = 1;   /* SO_TYPE: stream */
    } else if (host_opt(level, opt, &hl, &ho)) {
        getsockopt(f->s, hl, ho, (char *)&v, &vl);
    }
    G32(val) = (uint32_t)v;
    G32(plen) = 4;
    RET(0);
}

static void sock_name(Ctx *c, int peer) {
    Fd *f = fd_get((int)ARG(0), K_SOCK);
    struct sockaddr_in a;
    socklen_t len = sizeof a;
    if (!f) { fail(c, G_EBADF); return; }
    if ((peer ? getpeername : getsockname)(f->s, (struct sockaddr *)&a, &len)) { fail(c, net_errno()); return; }
    write_sockaddr(ARG(1), ARG(2), &a);
    RET(0);
}
HLE(nnsocketGetSockName) { sock_name(c, 0); }
HLE(nnsocketGetPeerName) { sock_name(c, 1); }

/* Bind goes to loopback when the server is on this PC, else to the any address */
HLE(nnsocketBind) {
    Fd *f = fd_get((int)ARG(0), K_SOCK);
    struct sockaddr_in a;
    if (!f) { fail(c, G_EBADF); return; }
    if (!read_sockaddr(ARG(1), (uint32_t)ARG(2), &a)) { fail(c, G_EAFNOSUPPORT); return; }
    a.sin_addr.s_addr = (ntohl(cfg_ip.s_addr) >> 24) == 127 ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);
    if (bind(f->s, (struct sockaddr *)&a, sizeof a)) { fail(c, net_errno()); return; }
    RET(0);
}
HLE(nnsocketListen) { fail(c, G_EOPNOTSUPP); }
HLE(nnsocketAccept) { fail(c, G_EOPNOTSUPP); }

/* a poll on one socket: >0 ready, 0 not within ms, <0 an error */
static int sock_ready(SOCKET s, int out, int ms) {
    PollFd p = {0};
    p.fd = s, p.events = (short)(out ? P_OUT : P_IN);
    return sock_poll(&p, 1, ms);
}

/* MsgHdr: name 0, namelen 8, iov 16, iovlen 24, control 32, controllen 40, flags 44; iovec {base, len} */
#define MAX_IOV 64
static int gather(uint64_t msg, IoBuf *b, int *nb) {
    if (!hos_guest_range(msg, 48)) return 0;
    const uint64_t iov = G64(msg + 16);
    const int n = (int)G32(msg + 24);
    if (n < 0 || n > MAX_IOV || (n && !hos_guest_range(iov, 16ULL * (uint64_t)n))) return 0;
    for (int i = 0; i < n; i++) {
        const uint64_t base = G64(iov + 16ULL * (uint64_t)i), len = G64(iov + 16ULL * (uint64_t)i + 8);
        if (len && !hos_guest_range(base, len)) return 0;
        b[i] = IOBUF(len ? GP(base) : NULL, len > 0x7FFFFFFF ? 0x7FFFFFFF : len);
    }
    *nb = n;
    return 1;
}

/* Send, Recv, SendMsg, RecvMsg over the buffers in b: the byte count, or -1 with errno set. MSG_PEEK 2 passes;
   MSG_DONTWAIT 0x80 on a blocking socket polls first; the rest (MSG_NOSIGNAL...) is dropped. */
static int64_t sock_io(Ctx *c, Fd *f, IoBuf *b, int nb, int flags, int out) {
    if ((flags & 0x80) && !f->nonblock && sock_ready(f->s, out, 0) == 0) { fail(c, G_EAGAIN); return -1; }
    const int away = f->nonblock ? 0 : hos_vcore_away();
    const int64_t n = sock_vio(f->s, b, nb, (flags & 2) != 0, out);
    const int e = n < 0 ? net_errno() : 0;
    if (away) hos_vcore_back();
    if (n < 0) { fail(c, e); return -1; }
    for (uint64_t left = out ? 0 : (uint64_t)n, i = 0; left && i < (uint64_t)nb; i++) {   /* (the bytes written into guest memory, marked) */
        const uint64_t k = left < IOBUF_LEN(b[i]) ? left : IOBUF_LEN(b[i]);
        if (k) HOS_WRITTEN(IOBUF_PTR(b[i]), k);
        left -= k;
    }
    return n;
}
/* Send / Recv(fd, buf, n, flags) */
static void sock_io_buf(Ctx *c, int out) {
    Fd *f = fd_get((int)ARG(0), K_SOCK);
    const uint64_t buf = ARG(1), n = ARG(2);
    if (!f) { fail(c, G_EBADF); return; }
    if (n && !hos_guest_range(buf, n)) { fail(c, G_EFAULT); return; }
    IoBuf b = IOBUF(n ? GP(buf) : NULL, n > 0x7FFFFFFF ? 0x7FFFFFFF : n);
    const int64_t r = sock_io(c, f, &b, 1, (int)ARG(3), out);
    if (r >= 0) RET((uint64_t)r);
}
HLE(nnsocketSend) { sock_io_buf(c, 1); }
HLE(nnsocketRecv) { sock_io_buf(c, 0); }
/* SendMsg / RecvMsg(fd, MsgHdr *, flags) */
static void sock_io_msg(Ctx *c, int out) {
    Fd *f = fd_get((int)ARG(0), K_SOCK);
    const uint64_t msg = ARG(1);
    IoBuf b[MAX_IOV];
    int nb = 0;
    if (!f) { fail(c, G_EBADF); return; }
    if (!gather(msg, b, &nb)) { fail(c, G_EINVAL); return; }
    const int64_t r = sock_io(c, f, b, nb, (int)ARG(2), out);
    if (r < 0) return;
    if (!out) G32(msg + 8) = 0, G32(msg + 40) = 0, G32(msg + 44) = 0;   /* (no source address, control messages or flags) */
    RET((uint64_t)r);
}
HLE(nnsocketSendMsg) { sock_io_msg(c, 1); }
HLE(nnsocketRecvMsg) { sock_io_msg(c, 0); }

HLE(nnsocketGetLastErrno) { RET((uint32_t)get_errno(c)); }
HLE(nnsocketSetLastErrno) { const int e = (int)ARG(0); set_errno(c, e); }

/* Poll: sockets and eventfds together (pollfd {int fd; short events, revents}). nn_applet.c's socket_poll calls it
   when the server is set: nnsocketPoll and nn::socket::detail::Poll answer alike. */
#define MAX_POLL 256
void porter_poll(Ctx *c) {
    const uint64_t g = ARG(0);
    const uint64_t n = ARG(1);
    const int timeout = (int)ARG(2);
    PollFd p[MAX_POLL];
    int map[MAX_POLL], np = 0, now = 0, ready = 0;
    if (n > MAX_POLL || (n && !hos_guest_range(g, 8 * n))) { fail(c, G_EINVAL); return; }
    for (uint64_t i = 0; i < n; i++) {
        const int fd = (int)G32(g + 8 * i);
        const short ev = *(int16_t *)GP(g + 8 * i + 4);
        int16_t *re = (int16_t *)GP(g + 8 * i + 6);
        *re = 0;
        map[i] = -1;
        if (fd < 0) continue;
        Fd *f = fd_get(fd, 0);
        if (!f) { *re = 0x20; now = 1; continue; }   /* POLLNVAL */
        if (f->kind == K_EVENT) {   /* (always writable; readable while its count is not 0) */
            if (ev & 4) *re |= 4, now = 1;
            if ((ev & 1) && f->count > 0) *re |= 1, now = 1;
            if (!(ev & 1) || *re & 1) continue;
        }
        short want = 0;
        if (ev & 1) want |= P_IN;
        if ((ev & 4) && f->kind == K_SOCK) want |= P_OUT;
        if (!want) continue;
        p[np].fd = f->s, p[np].events = want, p[np].revents = 0;
        map[i] = np++;
    }
    const int wait = now ? 0 : (timeout < 0 || timeout > 100 ? 100 : timeout);   /* (an infinite wait: a 100 ms slice, a spurious wake) */
    if (np) {
        const int away = wait ? hos_vcore_away() : 0;
        const int r = sock_poll(p, np, wait);
        const int e = r == SOCKET_ERROR ? net_errno() : 0;
        if (away) hos_vcore_back();
        if (r == SOCKET_ERROR) { fail(c, e); return; }
    } else if (wait) {
        hos_sleep_ns((int64_t)wait * 1000000);   /* (it gives the vcore up itself) */
    }
    for (uint64_t i = 0; i < n; i++) {
        int16_t *out = (int16_t *)GP(g + 8 * i + 6);
        if (map[i] >= 0) {
            const short re = p[map[i]].revents;
            Fd *f = fd_get((int)G32(g + 8 * i), 0);
            if (f && f->kind == K_EVENT) {
                if (f->count > 0) *out |= 1;
                else if (re & P_IN) {   /* (a wake-up byte sent after its read took the count: drained, or every poll returns at once) */
                    char drain[64];
                    recv(f->s, drain, sizeof drain, 0);
                }
            } else {
                if (re & (P_IN | POLLRDBAND)) *out |= 1;
                if (re & P_OUT) *out |= 4;
                if (re & POLLERR) *out |= 8;
                if (re & POLLHUP) *out |= 0x10;
                if (re & POLLNVAL) *out |= 0x20;
            }
        }
        if (*out) ready++;
    }
    RET((uint64_t)ready);
}

/* nn::socket::EventFd: a counter, its readiness a byte on a loopback pair. Off, all three answer 0, as the import
   stubs did: gRPC starts even offline, and its poll engine aborts the Porter thread if its wake-up fd fails. */
/* EventFd(u64 initial, EventFdFlags) -> fd */
HLE(_ZN2nn6socket7EventFdEmNS0_12EventFdFlagsE) {
    const uint64_t initial = ARG(0);
    SOCKET r, w;
    if (!porter_on()) { RET(0); return; }
    if (!loop_pair(&r, &w)) { fail(c, G_EMFILE); return; }
    const int fd = fd_new(K_EVENT, r, w, 0);
    if (fd < 0) { closesocket(r); closesocket(w); fail(c, G_EMFILE); return; }
    if (initial) { fd_get(fd, 0)->count = (LONG64)initial; send(w, "x", 1, SEND_FLAGS); }
    RET(fd);
}
/* EventFdWrite(fd, u64 value) -> 0 / -1 */
HLE(_ZN2nn6socket12EventFdWriteEim) {
    Fd *f = fd_get((int)ARG(0), K_EVENT);
    if (!porter_on()) { RET(0); return; }
    if (!f) { fail(c, G_EBADF); return; }
    if (InterlockedExchangeAdd64(&f->count, (LONG64)ARG(1)) == 0) send(f->w, "x", 1, SEND_FLAGS);
    RET(0);
}
/* EventFdRead(fd, u64* out) -> 0 / -1 (EAGAIN at 0: nothing blocks here) */
HLE(_ZN2nn6socket11EventFdReadEiPm) {
    Fd *f = fd_get((int)ARG(0), K_EVENT);
    const uint64_t out = ARG(1);
    if (!porter_on()) { RET(0); return; }
    if (!f) { fail(c, G_EBADF); return; }
    const LONG64 v = InterlockedExchange64(&f->count, 0);
    char drain[64];
    while (recv(f->s, drain, sizeof drain, 0) > 0) {}
    if (!v) { fail(c, G_EAGAIN); return; }
    if (out && hos_guest_range(out, 8)) G64(out) = (uint64_t)v;
    RET(0);
}
HLE(_ZN2nn6socket13IsInitializedEv) { RET(porter_on()); }

/* Name lookups: every name resolves to the server. One guest block per result: AddrInfo {flags 0, family 4,
   socktype 8, protocol 12, addrlen 16, canonname 24, addr 32, next 40}, the sockaddr at +64; freed blocks are reused. */
static uint64_t ai_free[64];
static int ai_nfree;
static SRWLOCK ai_lock = SRWLOCK_INIT;
static uint64_t ai_alloc(void) {
    uint64_t b = 0;
    AcquireSRWLockExclusive(&ai_lock);
    if (ai_nfree) b = ai_free[--ai_nfree];
    ReleaseSRWLockExclusive(&ai_lock);
    if (!b) b = hos_sys_alloc(128, 16);
    hos_guest_fill(b, 0, 128);
    return b;
}
/* a guest string copied into out, cut to cap - 1 bytes; "" when it is not in guest memory (nn_fs.c's gstr bounds) */
static const char *guest_str(uint64_t g, char *out, size_t cap) {
    size_t n = 0;
    if (g && g < (uint64_t)HOS_SPACE_END) {
        const uint64_t room = (uint64_t)HOS_SPACE_END - g;
        n = strnlen((const char *)GP(g), room < cap - 1 ? (size_t)room : cap - 1);
        memcpy(out, GP(g), n);
    }
    out[n] = 0;
    return out;
}
static void resolve(Ctx *c) {
    const uint64_t res = ARG(3);
    if (!porter_on() || !res || !hos_guest_range(res, 8)) { RET(4); return; }   /* EAI_FAIL */
    /* the report port when the caller asks for it (service ARG(1), a decimal string), else the service port */
    char name[256], svc[8], *end;
    guest_str(ARG(1), svc, sizeof svc);
    const uint16_t want = *svc && strtoul(svc, &end, 10) == cfg_report_port && !*end ? cfg_report_port : cfg_port;
    const uint64_t b = ai_alloc();
    G32(b + 4) = 2;      /* AF_INET */
    G32(b + 8) = 1;      /* SOCK_STREAM */
    G32(b + 12) = 6;     /* IPPROTO_TCP */
    G32(b + 16) = 16;
    G64(b + 32) = b + 64;
    uint8_t sa[16] = {16, 2};
    const uint16_t port = htons(want);
    memcpy(sa + 2, &port, 2);
    memcpy(sa + 4, &cfg_ip, 4);
    hos_guest_copy(b + 64, sa, 16);
    G64(res) = b;
    hos_log("porter: resolve %s -> %s:%u (the server)", *guest_str(ARG(0), name, sizeof name) ? name : "(none)",
            cfg_ip_text, want);
    RET(0);
}
HLE(nnsocketGetAddrInfo) { resolve(c); }
HLE(nnsocketGetAddrInfoWithOptions) { resolve(c); }
HLE(nnsocketFreeAddrInfo) {
    uint64_t b = ARG(0);
    AcquireSRWLockExclusive(&ai_lock);
    while (b && hos_guest_range(b, 128)) {
        const uint64_t next = G64(b + 40);
        if (ai_nfree < 64) ai_free[ai_nfree++] = b;
        b = next;
    }
    ReleaseSRWLockExclusive(&ai_lock);
}
HLE(nnsocketGAIStrError) {
    static uint64_t text;
    if (!text) {
        static const char msg[] = "name resolution failed (offline)";
        text = hos_sys_alloc(sizeof msg, 8);
        hos_guest_copy(text, msg, sizeof msg);
    }
    RET(text);
}
HLE(nnsocketResolverSetOption) { RET(0); }
HLE(nnsocketResolverGetOption) { RET(0); }
/* nn::nsd::ResolveEx(Fqdn* out, Fqdn const& in): the name unchanged (GetAddrInfo resolves it to the server) */
HLE(_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_) {
    if (ARG(0) && ARG(1) && hos_guest_range(ARG(0), 256) && hos_guest_range(ARG(1), 256)) {
        char tmp[256];
        memcpy(tmp, GP(ARG(1)), 256);
        tmp[255] = 0;
        hos_guest_copy(ARG(0), tmp, 256);
    }
    RET(0);
}

/* nn::nifm */
HLE(_ZN2nn4nifm10InitializeEv) { RET(0); }
HLE(_ZN2nn4nifm18IsNetworkAvailableEv) { RET(porter_on()); }
HLE(_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv) {
    static int told;
    if (!told++) hos_log("porter: network request: %s", porter_on() ? "available (the Zelda Notes server)" : "offline");
}
HLE(_ZN2nn4nifm20CancelNetworkRequestEv) {}
HLE(_ZN2nn4nifm31HandleNetworkRequestErrorResultEv) { RET(0); }
/* GetCurrentProxySetting(ProxySetting*): no proxy (its first byte, enabled, 0) */
HLE(_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE) {
    if (ARG(0) && hos_guest_range(ARG(0), 1)) *(uint8_t *)GP(ARG(0)) = 0;
    RET(0);
}

/* nn::time::AsyncEnsureNetworkClockAvailabilityTask: done at once, with success (the network clock is the host's).
   NPLN's login (main 0x82150460) waits for its finish event; the SDK's own aborted on the time service IPC. */
static volatile LONG clock_done;
static uint64_t clock_event;
static void clock_event_init(void) {
    clock_event = hos_sys_alloc(0x80, 16);   /* (a SystemEventType's room, more than it needs) */
    hos_system_event_init(clock_event, 0);
    hos_system_event_signal(clock_event);
}
HLE(_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskC1Ev) {}
HLE(_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTaskD1Ev) {}
HLE(_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask10InitializeENS_2os14EventClearModeE) { RET(0); }
HLE(_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9StartTaskEv) {
    static int told;
    if (!told++) hos_log("porter: the network clock: the host's, available");
    RET(0);
}
HLE(_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask14GetFinishEventEv) {
    run_once(&clock_done, clock_event_init);
    RET(clock_event);
}
HLE(_ZN2nn4time39AsyncEnsureNetworkClockAvailabilityTask9GetResultEv) { RET(0); }

/* nn::crypto::GenerateCryptographicallyRandomBytes(void* buf, size_t n): the host's RNG. The SDK's own asks the csrng
   service over IPC; Porter's thread (main 0x82507050) aborted there once logged in. */
HLE(_ZN2nn6crypto36GenerateCryptographicallyRandomBytesEPvm) {
    const uint64_t buf = ARG(0), n = ARG(1);
    if (!n || !hos_guest_range(buf, n)) return;
    random_bytes(GP(buf), n);
    HOS_WRITTEN(GP(buf), (size_t)n);
}

/* nn::ssl::Initialize: Porter's start calls it just before it builds the gRPC client, where the game turns TLS off */
HLE(_ZN2nn3ssl10InitializeEv) {
    if (porter_on()) game_online_start();
    RET(0);
}

/* nnssl* (libcurl's TLS backend: the uploads, which NPLN allows on https:// only): no TLS, the bytes go over the
   game's socket as they are (the socket is already the server's: connect refuses anything else). The server's report
   port takes them as plain HTTP. Shapes from libcurl's nnssl backend (main 0x824FB0A0): Read/Write/Peek(conn,
   buf, int *done, u32 len), Pending(conn, int *n), DoHandshakeWithCertBuffer(conn, int *, int *). Read and Peek answer
   "would block" (0x1987B) when nothing is in, as curl expects. */
enum { SSL_WOULD_BLOCK = 0x1987B, SSL_FAILED = 0x1A7B };

/* the socket a connection (the game's nnsslConnection, by its address) was given; NULL when none */
static Fd *conn_fd(uint64_t conn) {
    Fd *f = NULL;
    AcquireSRWLockShared(&fd_lock);
    for (int i = 0; i < NFD && !f && conn; i++)
        if (fds[i].kind == K_SOCK && fds[i].ssl == conn) f = &fds[i];
    ReleaseSRWLockShared(&fd_lock);
    return f;
}
static void conn_unbind(uint64_t conn) {
    for (Fd *f; (f = conn_fd(conn)) != NULL;) f->ssl = 0;
}
/* Read, Peek, Write (conn, buf, int *done, u32 len): the connection's socket; NULL once SSL_FAILED is returned */
static Fd *conn_io_args(Ctx *c) {
    Fd *f = conn_fd(ARG(0));
    const uint64_t buf = ARG(1), done = ARG(2);
    const uint32_t len = (uint32_t)ARG(3);
    if (!f || !done || !hos_guest_range(done, 4) || (len && !hos_guest_range(buf, len))) { RET(SSL_FAILED); return NULL; }
    return f;
}

static void conn_read(Ctx *c, int peek) {
    Fd *f = conn_io_args(c);
    if (!f) return;
    const uint64_t buf = ARG(1), done = ARG(2);
    const uint32_t len = (uint32_t)ARG(3);
    if (!f->nonblock) {   /* (never blocks) */
        const int ready = sock_ready(f->s, 0, 0);
        if (ready <= 0) { RET(ready < 0 ? SSL_FAILED : SSL_WOULD_BLOCK); return; }
    }
    const int r = (int)recv(f->s, (char *)GP(buf), (int)(len > 0x7FFFFFFF ? 0x7FFFFFFF : len), peek ? MSG_PEEK : 0);
    if (r == SOCKET_ERROR) { RET(would_block() ? SSL_WOULD_BLOCK : SSL_FAILED); return; }
    if (r > 0) HOS_WRITTEN(GP(buf), (size_t)r);
    G32(done) = (uint32_t)r;   /* (0: the server closed) */
    RET(0);
}
HLE(nnsslConnectionRead) { conn_read(c, 0); }
HLE(nnsslConnectionPeek) { conn_read(c, 1); }
/* Write: all of it (up to 15 s for room on a non-blocking socket), the vcore given up meanwhile */
HLE(nnsslConnectionWrite) {
    Fd *f = conn_io_args(c);
    if (!f) return;
    const char *p = (const char *)GP(ARG(1));
    const uint64_t done = ARG(2);
    const uint32_t len = (uint32_t)ARG(3);
    uint32_t off = 0;
    const int away = hos_vcore_away();
    while (off < len) {
        const int r = (int)send(f->s, p + off, (int)(len - off), SEND_FLAGS);
        if (r > 0) off += (uint32_t)r;
        else if (r < 0 && would_block() && sock_ready(f->s, 1, 15000) > 0) continue;
        else break;
    }
    if (away) hos_vcore_back();
    if (off < len) {
        hos_log_at(HOS_LOG_WARN, "porter: upload connection (fd %d): write failed", (int)(f - fds) + FD_BASE);
        RET(SSL_FAILED);
        return;
    }
    G32(done) = len;
    RET(0);
}
HLE(nnsslConnectionPending) {   /* (conn, int *n): nothing is buffered here, the socket holds what came in */
    if (ARG(1) && hos_guest_range(ARG(1), 4)) G32(ARG(1)) = 0;
    RET(conn_fd(ARG(0)) ? 0 : SSL_FAILED);
}
HLE(nnsslConnectionCreate) {   /* (conn, context): a connection address the game reuses starts unbound */
    if (!porter_on() || !ARG(0)) { RET(SSL_FAILED); return; }
    conn_unbind(ARG(0));
    RET(0);
}
HLE(nnsslConnectionSetSocketDescriptor) {   /* (conn, fd) */
    Fd *f = fd_get((int)ARG(1), K_SOCK);
    if (!ARG(0) || !f) { RET(SSL_FAILED); return; }
    conn_unbind(ARG(0));
    f->ssl = ARG(0);
    RET(0);
}
HLE(nnsslConnectionDoHandshakeWithCertBuffer) {   /* (conn, int *, int *): no handshake, the connection is ready */
    Fd *f = conn_fd(ARG(0));
    for (int i = 1; i <= 2; i++)
        if (ARG(i) && hos_guest_range(ARG(i), 4)) G32(ARG(i)) = 0;
    if (!f) { RET(SSL_FAILED); return; }
    hos_log("porter: upload connection (fd %d): plain, no TLS", (int)(f - fds) + FD_BASE);
    RET(0);
}
HLE(nnsslConnectionDestroy) { conn_unbind(ARG(0)); RET(0); }
HLE(nnsslConnectionGetConnectionId) {   /* (conn, u64 *id): its fd, nonzero, so libcurl's close destroys it */
    Fd *f = conn_fd(ARG(0));
    if (ARG(1) && hos_guest_range(ARG(1), 8)) G64(ARG(1)) = f ? (uint64_t)(f - fds) + FD_BASE : 0;
    RET(f ? 0 : SSL_FAILED);
}
HLE(nnsslConnectionGetNextAlpnProto) {   /* (conn, int *state, buf, int *len, max): none negotiated (HTTP/1.1) */
    if (ARG(1) && hos_guest_range(ARG(1), 4)) G32(ARG(1)) = 0;
    if (ARG(3) && hos_guest_range(ARG(3), 4)) G32(ARG(3)) = 0;
    RET(0);
}
HLE(nnsslConnectionGetVerifyCertError) {   /* (conn, result *): none */
    if (ARG(1) && hos_guest_range(ARG(1), 4)) G32(ARG(1)) = 0;
    RET(0);
}
HLE(nnsslConnectionGetServerCertDetail) { RET(SSL_FAILED); }   /* (asked only for a pinned key, which NPLN does not set) */
HLE(nnsslConnectionSetHostName) { RET(0); }
HLE(nnsslConnectionSetOption) { RET(0); }
HLE(nnsslConnectionSetVerifyOption) { RET(0); }
HLE(nnsslConnectionSetSessionCacheMode) { RET(0); }
HLE(nnsslConnectionSetNextAlpnProto) { RET(0); }
HLE(nnsslConnectionSetServerCertBuffer) { RET(0); }
HLE(nnsslConnectionSetIoMode) { RET(0); }
/* the context setup succeeds with a context id of 1 */
static void ssl_id(uint64_t out) { if (out && hos_guest_range(out, 8)) G64(out) = 1; }
HLE(nnsslInitialize) { RET(0); }
HLE(nnsslContextGetContextId) { ssl_id(ARG(1)); RET(0); }            /* (context, u64 *id) */
HLE(_ZN2nn3ssl7Context6CreateENS1_10SslVersionE) { ssl_id(ARG(0)); RET(0); }   /* (this: its id at +0, version) */
HLE(_ZN2nn3ssl7Context15ImportServerPkiEPmPKcjNS0_17CertificateFormatE) { ssl_id(ARG(1)); RET(0); }   /* (this, u64 *id, ...) */
HLE(_ZN2nn3ssl7Context15ImportClientPkiEPmPKcS4_jj) { ssl_id(ARG(1)); RET(0); }
HLE(_ZN2nn3ssl7Context9ImportCrlEPmPKcj) { ssl_id(ARG(1)); RET(0); }
HLE(nnsslFinalize) { RET(0); }
HLE(nnsslContextDestroy) { RET(0); }
HLE(_ZN2nn3ssl7Context7DestroyEv) { RET(0); }
HLE(_ZN2nn3ssl7ContextC1Ev) { if (ARG(0) && hos_guest_range(ARG(0), 8)) G64(ARG(0)) = 0; }
HLE(_ZN2nn3ssl7ContextD1Ev) {}

/* Play reports: posted to http://<ip>:<report port>/prepo by a thread of their own */
typedef struct Report { struct Report *next; char event[33]; uint32_t n; unsigned char data[]; } Report;
static Report *rq_head, **rq_tail = &rq_head;
static SRWLOCK rq_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE rq_cv = CONDITION_VARIABLE_INIT;
static int rq_thread, rq_len;
#define RQ_MAX 256   /* (reports waiting; past it new ones are dropped, so an unreachable server costs bounded memory) */

static DWORD WINAPI report_thread(LPVOID p) {
    (void)p;
    for (;;) {
        AcquireSRWLockExclusive(&rq_lock);
        while (!rq_head) SleepConditionVariableSRW(&rq_cv, &rq_lock, INFINITE, 0);
        Report *r = rq_head;
        rq_head = r->next;
        if (!rq_head) rq_tail = &rq_head;
        rq_len--;
        ReleaseSRWLockExclusive(&rq_lock);
        SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s != INVALID_SOCKET) sock_timeouts(s, 5000);   /* (a server that never answers or closes holds up one report, not the rest) */
        struct sockaddr_in a = {0};
        a.sin_family = AF_INET, a.sin_addr = cfg_ip, a.sin_port = htons(cfg_report_port);
        char head[256];
        const int hl = snprintf(head, sizeof head, "POST /prepo HTTP/1.0\r\nHost: porter\r\nX-Event-Id: %s\r\n"
                                "Content-Type: application/octet-stream\r\nContent-Length: %u\r\n\r\n", r->event, r->n);
        if (s != INVALID_SOCKET && !connect(s, (struct sockaddr *)&a, sizeof a)) {
            IoBuf parts[2] = {IOBUF(head, hl), IOBUF(r->data, r->n)};   /* (one send: no Nagle wait between them) */
            sock_vio(s, parts, 2, 0, 1);
            shutdown(s, 1);   /* (SD_SEND, SHUT_WR) */
            char sink[256];
            while (recv(s, sink, sizeof sink, 0) > 0) {}
        } else {
            static int told;
            if (!told++)
                hos_log_at(HOS_LOG_WARN, "porter: play report %s not delivered: nothing listens on port %u", r->event, cfg_report_port);
        }
        if (s != INVALID_SOCKET) closesocket(s);
        free(r);
    }
    return 0;
}

/* PlayReport (PlayReportImpl): event id char[32] at +0, the buffer at +40, its size at +48, the bytes written at +56 */
void porter_play_report(uint64_t report) {
    if (!porter_on() || !report || !hos_guest_range(report, 64)) return;
    const uint64_t buf = G64(report + 40), used = G64(report + 56);
    if (!buf || used > (1u << 20) || (used && !hos_guest_range(buf, used))) return;
    Report *r = malloc(sizeof *r + (size_t)used);
    if (!r) return;
    memcpy(r->event, GP(report), 32);
    r->event[32] = 0;
    for (char *p = r->event; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == '\r' || *p == '\n') *p = '_';
    r->n = (uint32_t)used;
    memcpy(r->data, GP(buf), (size_t)used);
    r->next = NULL;
    AcquireSRWLockExclusive(&rq_lock);
    if (rq_len >= RQ_MAX) {
        ReleaseSRWLockExclusive(&rq_lock);
        static int told;
        if (!told++) hos_log_at(HOS_LOG_WARN, "porter: play reports dropped: %d are still waiting for the server", RQ_MAX);
        free(r);
        return;
    }
    rq_len++;
    *rq_tail = r, rq_tail = &r->next;
    if (!rq_thread) {
        HANDLE t = CreateThread(NULL, 0, report_thread, NULL, 0, NULL);
        if (t) CloseHandle(t), rq_thread = 1;
    }
    ReleaseSRWLockExclusive(&rq_lock);
    WakeConditionVariable(&rq_cv);
}
