/* (longshot) The network broker (host/broker.c, docs/dev/reference/sandbox.md#the-broker): a small process the game starts before it
   confines itself (host/sandbox_linux.c), which keeps what the confined game cannot have: sending a
   crash report, opening a link or a folder on the desktop. The game, and the crash window's helper, ask it over a channel of
   their own (host/broker_frame.h has the messages). Linux: host/broker.c, a process of its own over socket pairs. Windows:
   host/broker_windows.c, the outer process of host/sandbox_windows.c's relaunch, over a named pipe: it serves the same
   calls but these, which have no meaning there and say so: hos_broker_dbus_proxy (no session bus: HOS_BROKER_NOT_ON_WINDOWS),
   hos_broker_own_scope (systemd's), hos_broker_child_channel (a child connects to the pipe by its name) and
   hos_broker_main (no `--broker` process), each -1 but the first.

   Mods' network and local IPC (spec 9.4, host/broker_net.h) are served by the broker too, on a channel of its own (BROKER_NET_CHANNEL). */
#pragma once
#include <stddef.h>

/* (the game, before the sandbox) the broker started, or the one a restart handed down adopted (LONGSHOT_BROKER_FD): 1 running.
   game_dir: the game folder, with or without its separator; the broker reads its longshot_version.txt itself */
int hos_broker_launch(const char *game_dir);
/* main()'s first call: the broker's own work and its exit code (`longshot --broker <fd> <game folder>`), -1 for anything else */
int hos_broker_main(int argc, char **argv);
/* whether this process holds a channel to a broker; whether that broker is a restart's (this process is confined already) */
int hos_broker_running(void);
int hos_broker_adopted(void);
/* (the crash window's helper) the channel the game handed it (LONGSHOT_BROKER_FD), taken: its fd (kept open by the helper's
   close_inherited), -1 none */
int hos_broker_from_env(void);
/* a new channel for a child process, which it receives as LONGSHOT_BROKER_FD: its fd (close it once the child has it), -1 none */
int hos_broker_child_channel(void);
/* (a restart, host/hos_relaunch.c) envp with LONGSHOT_BROKER_FD=<the channel> added, the channel kept across execve: malloc'd
   (its strings envp's and one of its own), or envp itself when there is no broker */
char **hos_broker_exec_env(char **envp);

/* a https:// link (under the addresses the broker allows) or a folder or text file of the game folder's logs/ and
   bug-reports/, opened on the desktop: 1 opened, 0 refused or failed, -1 no broker */
int hos_broker_open(const char *what);
/* the crash report in the file at path sent to the address in the game folder's longshot_version.txt: the HTTP status (0 no
   answer), *body the answer's body (malloc'd, NULL none); -1 no broker */
int hos_broker_crash_send(const char *path, char **body);
/* this process and the broker moved into a systemd scope of their own (so they outlive an out-of-memory stop of the game's):
   1 asked, 0 refused, -1 no broker */
int hos_broker_own_scope(void);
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

/* (host/sandbox_linux.c and sandbox_windows.c, before the broker starts) the trust file (host/mods_trust.h: the game's list's,
   mods-trust.json) the broker keeps the player's yes in: named before the game is confined, so the confined game cannot
   name another */
void hos_broker_trust_file(const char *path);
/* (host/mods.c) a change of the trust file (a mod's code accepted: key "accepted", value its hash; the unsafe tier's grants:
   "granted", a JSON array) asked of the broker, which keeps only a narrowing (a grant taken back) for the confined game, as
   it cannot write the file and may have been taken over: 1 kept, 0 refused or failed (code accepted or an unsafe grant
   added: that yes lasts this run), -1 no broker (an unconfined game writes the file itself) */
int hos_broker_trust_set(const char *id, const char *key, const char *value);

#ifdef _WIN32
/* (Windows, host/sandbox_windows.c) the outer process's broker over the pipe it made, until every process of the job (the
   confined game, its restarts, its crash window) has ended: the confined game's exit code. pipe: the first instance, made by
   hos_broker_win_listen; job, game: the job object and the game's process handle; container_sid: the container's SID (only a
   client in it is served); game_dir: the game folder (its logs\ and bug-reports\, its longshot_version.txt) */
int hos_broker_win_listen(const char *name, const char *user_sid, const char *container_sid, void **pipe);
int hos_broker_win_serve(void *pipe, const char *name, void *job, void *game, const void *container_sid, const char *game_dir);
#endif
