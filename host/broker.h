/* (longshot) The network broker (host/broker.c, docs/dev/reference/sandbox.md#the-broker): a small process the game starts before it
   confines itself (host/sandbox_linux.c), which keeps what the confined game cannot have: sending a
   performance summary, opening a link or a folder on the desktop. The game asks it over a channel of its own
   (host/broker_frame.h has the messages). Linux: host/broker.c, a process of its own over socket pairs. Windows:
   host/broker_windows.c, the game's program started unconfined by the builder beside the confined game, over pipe
   pairs the builder made: it serves the same calls but hos_broker_dbus_proxy (no session bus: HOS_BROKER_NOT_ON_WINDOWS).

   Mods' network and local IPC (spec 9.4, host/broker_net.h) are served by the broker too, on a channel of its own (BROKER_NET_CHANNEL). */
#pragma once
#include <stddef.h>

/* (the game, before the sandbox) the broker started, or the one a restart handed down adopted (LONGSHOT_BROKER_FD): 1 running.
   game_dir: the game folder, with or without its separator; the broker reads its longshot_version.txt itself */
int hos_broker_launch(const char *game_dir);
/* main()'s first call: the broker's own work and its exit code (`longshot-game --broker <fd> <game folder>`), -1 for anything else */
int hos_broker_main(int argc, char **argv);
/* whether this process holds a channel to a broker; whether that broker is a restart's (this process is confined already) */
int hos_broker_running(void);
int hos_broker_adopted(void);
/* (a restart, host/hos_relaunch.c) envp with LONGSHOT_BROKER_FD=<the channel> added, the channel kept across execve: malloc'd
   (its strings envp's and one of its own), or envp itself when there is no broker */
char **hos_broker_exec_env(char **envp);

/* a https:// link (under the addresses the builder allows) or a folder or text file of the game folder's logs/ and
   bug-reports/, opened on the desktop by the builder (its channel's `open`, build_driver::broker; game/game.h
   game_builder_open): 1 opened, 0 refused or failed, -1 no channel to a builder */
int hos_broker_open(const char *what);
/* (host/broker_net.c's bnet_link_open, through bnet_use_broker) a channel of mods' network engine, which the broker serves on
   a thread of its own: Linux its fd (the link takes it), Windows its handle's value (it fits an int: Windows' handles are
   32 bits); -1 none (no broker, one already served, or it failed) */
int hos_broker_net_channel(void);
/* (host/sandbox_linux.c, before the sandbox) the broker's filtered session bus (host/broker_dbus.c): 1 with its socket's path
   in out, 0 none (no session bus, or it failed), -1 no broker. Windows: HOS_BROKER_NOT_ON_WINDOWS always (out ""), whether a
   broker runs or not: a session bus is Linux's (D-Bus), and the Windows broker has none to filter */
#define HOS_BROKER_NOT_ON_WINDOWS (-2)
int hos_broker_dbus_proxy(char *out, size_t cap);
/* (the renderer, MkwVkHost.broker_perf_send) a performance summary's file posted by the broker, on a channel of its own so
   the game's is not held while it waits: the HTTP status, 0 no answer (or refused), -1 no broker (the renderer posts it
   itself). path: UTF-8 (Windows: the broker opens it as the confined game, by its whole path) */
int hos_broker_perf_send(const char *path);
/* (the renderer, MkwVkHost.broker_save_download) size bytes at data saved by the broker as name (a name of Longshot's:
   longshot-<...>.zip) in the player's Downloads folder, the folder opened when show: 1 saved (dir: the folder, *where 0
   Downloads, 1 the home folder), 0 refused or failed, -1 no broker. Linux hands the bytes beside the request as a memory
   file; Windows writes them to a file of the confined game's own temp folder first, which the broker reads as the game */
int hos_broker_save_download(const char *name, const void *data, size_t size, int show, char *dir, size_t cap, int *where);

/* (host/sandbox_linux.c and sandbox_windows.c, before the broker starts) the trust file (the profile's trust.json:
   game/crates/api/src/loader/trust.rs) the broker keeps the player's yes in: named before the game is confined, so the confined game cannot
   name another */
void hos_broker_trust_file(const char *path);
/* (host/game_host.c hos_trust_set, for the game side's loader) a change of the trust file (a mod's code accepted: key "accepted", value its hash; the unsafe tier's grants:
   "granted", a JSON array) asked of the broker, which keeps only a narrowing (a grant taken back) for the confined game, as
   it cannot write the file and may have been taken over: 1 kept, 0 refused or failed (code accepted or an unsafe grant
   added: that yes lasts this run), -1 no broker (an unconfined game writes the file itself) */
int hos_broker_trust_set(const char *id, const char *key, const char *value);

#ifdef _WIN32
/* (Windows) The broker's connections: message-mode pipe pairs the builder makes for each run (build_core::sandbox_windows),
   their server ends given to the broker (the game's program with LONGSHOT_BROKER_SERVE, hos_broker_win_main), their game ends
   to the confined game in LONGSHOT_BROKER_HANDLES, in this order, each in sbxw_handle_text's form. No named pipe: no other
   process can connect */
#define BROKER_WIN_HANDLES_ENV "LONGSHOT_BROKER_HANDLES"
#define BROKER_WIN_SERVE_ENV "LONGSHOT_BROKER_SERVE"
/* (host/sandbox_windows.c hos_sandbox_start, LONGSHOT_BROKER_SERVE given) the broker's work, until the game has ended: its
   exit code */
int hos_broker_win_main(int argc, char **argv);
enum { BROKER_WIN_MAIN, BROKER_WIN_SIDE, BROKER_WIN_PADS, BROKER_WIN_FILES, BROKER_WIN_SLOTS };
/* (the confined game, host/hos_file_windows.c) one BROKER_FILE request (host/broker_files.h) on the file channel: the
   reply's result, its data in out (*out_n bytes); -1 no broker or no answer */
int hos_broker_file(const void *payload, size_t n, void *out, size_t out_cap, size_t *out_n);
#endif
