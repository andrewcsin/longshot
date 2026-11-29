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
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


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

#else
typedef int broker_linux_unused;   /* (Windows: host/broker_windows.c) */
#endif
