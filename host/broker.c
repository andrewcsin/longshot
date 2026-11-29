/* (longshot) Linux: what the confined game once asked a broker process of is the builder's now, over the game's channel
   (build_driver::broker, build_driver::net; docs/dev/reference/sandbox.md#what-the-builder-does-for-the-game). No broker process is started: these
   are the calls host/ and the renderer make, each the builder's op through game/game.h's game_builder_* exports:
   - links, logs and bug reports opened: `open`;
   - a performance summary posted: `perf_send`;
   - a download saved: `save_download`, the bytes a memory file beside the request;
   - mods' network and local IPC: `net_channel`, the channel's end beside the reply (host/broker_net.c's link,
     bnet_use_broker).
   And the pads: the builder reads them (build_core::pads, SDL3 in the builder), the game's end of a SOCK_SEQPACKET pair in
   LONGSHOT_PADS_FD (hos_broker_pad_exchange; the client is host/pad_remote.c): the confined game opens no input device.
   Windows: host/broker_windows.c, the same calls and the builder's pipes for the files and the pads. */
#ifndef _WIN32
#include "broker.h"
#include "../game/game.h"   /* (game_builder_*: the builder's ops, over the game's channel) */
#if defined(__has_include)
#if __has_include("broker_net.h")
#include "broker_net.h"
#define BROKER_HAS_NET 1
#endif
#endif
#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "broker_frame.h"
#include "pad_broker.h"
#include <fcntl.h>
#include <time.h>

/* (host/broker.h BROKER_WIN_PADS's number, the channel's reconnect slot for the pads on either system) */
#define BROKER_PADS_SLOT 1
static void fcntl_cloexec(int fd) { fcntl(fd, F_SETFD, FD_CLOEXEC); }

void hos_log(const char *fmt, ...);

// doc: docs/dev/reference/sandbox.md#what-the-builder-does-for-the-game
int hos_broker_launch(const char *game_dir) {
    (void)game_dir;
    /* (a run the sandbox set out to confine: mods' network is the builder's or none, never an engine of the game's) */
#ifdef BROKER_HAS_NET
    bnet_use_broker(game_builder_net_running, hos_broker_net_channel);
#endif
    return game_builder_net_running();
}
char **hos_broker_exec_env(char **envp) { return envp; }   /* (no broker's channel to hand down: the builder holds it all) */

/* (the builder opens it: the `open` op of the game's channel) */
int hos_broker_open(const char *what) { return game_builder_open(what); }

/* (the builder posts it: the `perf_send` op, the path made whole here, as the builder checks it against the game folder's
   perf_pending/) */
int hos_broker_perf_send(const char *path) {
    char *full = path ? realpath(path, NULL) : NULL;
    if (!full) return 0;
    const int r = game_builder_perf_send(full);
    free(full);
    return r;
}

/* (the builder saves it: the `save_download` op, the bytes a memory file beside the request) */
int hos_broker_save_download(const char *name, const void *data, size_t size, int show, char *dir, size_t cap, int *where) {
    return game_builder_save_download(name, data, size, show, dir, cap, where);
}

/* (the builder's engine: the `net_channel` op, its end beside the reply) */
int hos_broker_net_channel(void) { return game_builder_net_channel(); }

/* ---- the pads ---- */
static int pads = -1;   /* the connection; -1 none */
static int pads_state;  /* 0 not greeted, 1 the builder serves the pads, -1 it does not (no connection) */

/* One request on the pads connection and its reply (within timeout_ms): the reply's result, its data in out (*out_n
   bytes); -1 no answer (the connection is let go) */
static int pads_request(uint16_t type, const void *payload, size_t n, void *out, size_t cap, size_t *out_n, int timeout_ms) {
    *out_n = 0;
    static uint8_t buf[BROKER_HEADER + BROKER_PAYLOAD_MAX + 1];
    if (pads < 0 || !broker_send(pads, type, payload, n, -1)) goto gone;
    struct pollfd p = {pads, POLLIN, 0};
    int r = poll(&p, 1, timeout_ms);
    while (r < 0 && errno == EINTR) r = poll(&p, 1, timeout_ms);
    if (r <= 0) goto gone;
    BrokerFrame f;
    int fd = -1;
    if (broker_recv(pads, buf, sizeof buf, 1, &f, &fd) != BROKER_PARSE_OK || fd >= 0 || f.type != (type | BROKER_REPLY) ||
        f.length < 4 || f.length - 4 > cap) {
        if (fd >= 0) close(fd);
        goto gone;
    }
    memcpy(out, f.payload + 4, f.length - 4);
    *out_n = f.length - 4;
    return (int)broker_le32(f.payload);
gone:
    if (pads >= 0) close(pads), pads = -1;
    return -1;
}
/* The pads connection made (the builder's LONGSHOT_PADS_FD the first time, its `reconnect` after) and greeted: 1 */
static int pads_connect(void) {
    static int taken;
    if (pads >= 0) return 1;
    int fd = -1;
    if (!taken) {
        taken = 1;
        const char *v = getenv("LONGSHOT_PADS_FD");
        char *end = NULL;
        const long n = v && *v ? strtol(v, &end, 10) : -1;
        fd = end && !*end && n > 2 && n < 1 << 20 ? (int)n : -1;
        unsetenv("LONGSHOT_PADS_FD");   /* (nothing this game starts is told it) */
    } else {
        const long long h = game_builder_reconnect(BROKER_PADS_SLOT);
        fd = h >= 0 && h < 1 << 20 ? (int)h : -1;
    }
    if (fd < 0) return 0;
    fcntl_cloexec(fd);
    pads = fd;
    uint8_t v[8], back[8];
    size_t n = 0;
    broker_put32(v, BROKER_VERSION);
    broker_put32(v + 4, BROKER_PADS);
    return pads_request(BROKER_HELLO, v, 8, back, sizeof back, &n, 3000) == BROKER_OK && n >= 8 &&
           broker_le32(back) == BROKER_VERSION && (broker_le32(back + 4) & (1u << BROKER_PADS));
}
int hos_broker_has_pads(void) {
    if (!pads_state) pads_state = pads_connect() ? 1 : -1;
    return pads_state == 1;
}
/* (the controller poller alone) a lost connection gives neutral input and a reconnect at most once a second */
int hos_broker_pad_exchange(const BrokerPadRequest *payload, BrokerPadSnapshot *out) {
    static struct timespec retry;
    static int warned;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec < retry.tv_sec || (now.tv_sec == retry.tv_sec && now.tv_nsec < retry.tv_nsec)) return 0;
    size_t n = 0;
    int result = pads < 0 && !pads_connect() ? -1
                 : pads_request(BROKER_PADS, payload, sizeof *payload, out, sizeof *out, &n, 5000);
    if (result != BROKER_OK || !broker_pad_snapshot_valid(out, n)) {
        if (pads >= 0) close(pads), pads = -1;
        retry = now, retry.tv_sec += 1;
        if (!warned) hos_log("hid: the builder's controller request failed (%d); retrying", result), warned = 1;
        return 0;
    }
    if (warned) hos_log("hid: the builder's controllers recovered"), warned = 0;
    return 1;
}
#else
typedef int broker_linux_unused;   /* (Windows: host/broker_windows.c) */
#endif
