/* (longshot) What the confined game cannot have itself (docs/dev/reference/sandbox.md#the-broker): links opened, a performance
   summary sent, a download saved and mods' network are the builder's, over the game's channel (game/game.h game_builder_*).
   Linux: host/broker.c, those calls alone; no broker process. Windows: host/broker_windows.c, the same calls, and a broker
   process the builder starts beside the confined game for the player's files (BROKER_FILE) and the pads (BROKER_PADS), over
   pipe pairs the builder made (host/broker_frame.h has the messages). */
#pragma once
#include <stddef.h>

/* (the game, before the sandbox) mods' network routed to the builder (bnet_use_broker), and on Windows the broker's
   connection made: 1 the builder (Linux) or the broker (Windows) serves the game. game_dir: unused (the builder knows it) */
int hos_broker_launch(const char *game_dir);
#ifdef _WIN32
/* whether this process holds a channel to the Windows broker; whether it was handed down (always: the builder made it) */
int hos_broker_running(void);
int hos_broker_adopted(void);
#endif
/* (a restart, host/hos_relaunch.c) envp as it is: nothing to hand down, the builder holds it all */
char **hos_broker_exec_env(char **envp);

/* a https:// link (under the addresses the builder allows) or a folder or text file of the game folder's logs/ and
   bug-reports/, opened on the desktop by the builder (its channel's `open`, build_driver::broker; game/game.h
   game_builder_open): 1 opened, 0 refused or failed, -1 no channel to a builder */
int hos_broker_open(const char *what);
/* (host/broker_net.c's bnet_link_open, through bnet_use_broker) a channel of mods' network engine, which the broker serves on
   a thread of its own: Linux its fd (the link takes it), Windows its handle's value (it fits an int: Windows' handles are
   32 bits); -1 none (no broker, one already served, or it failed) */
int hos_broker_net_channel(void);
/* (the renderer, MkwVkHost.broker_perf_send) a performance summary's file of the game folder's perf_pending/ posted by the
   builder (its channel's `perf_send`, build_driver::broker; game/game.h game_builder_perf_send), which checks the path and
   reads the stamp's perf_reports= itself: the HTTP status, 0 no answer (or refused), -1 no builder or no address (the
   renderer posts it itself). path: UTF-8, made whole here */
int hos_broker_perf_send(const char *path);
/* (the renderer, MkwVkHost.broker_save_download) size bytes at data saved by the broker as name (a name of Longshot's:
   longshot-<...>.zip) in the player's Downloads folder, the folder opened when show: 1 saved (dir: the folder, *where 0
   Downloads, 1 the home folder), 0 refused or failed, -1 no broker. Linux hands the bytes beside the request as a memory
   file; Windows writes them to a file of the confined game's own temp folder first, which the broker reads as the game */
int hos_broker_save_download(const char *name, const void *data, size_t size, int show, char *dir, size_t cap, int *where);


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
