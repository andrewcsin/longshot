/* (longshot) The process sandbox (docs/dev/reference/sandbox.md): Linux's in host/sandbox_linux.c (Landlock and seccomp, in this
   process), Windows' in host/sandbox_windows.c (this process starts the game again in an AppContainer and stays outside as its
   broker). Every run of the game confines itself by default, where the platform allows it. HOS_SANDBOX: unset or 1 confine,
   0 never, strict always and refusing to start unconfined */
#pragma once

/* (main(), before SDL, the sound or Vulkan start a thread) the process confined (Linux: the broker started first; Windows: the
   game started again inside the AppContainer, this process its broker until it ends): 0 go on (confined or not, the log
   says), -1 HOS_SANDBOX=strict could not confine it: main() ends the start; 1 (Windows) this process has served the
   confined game, or the launcher's --sandbox-revoke, and the run is over: main() returns hos_sandbox_exit_code() */
int hos_sandbox_start(int argc, char **argv);
/* (Windows) the exit code of the run hos_sandbox_start returned 1 for: the confined game's, or --sandbox-revoke's */
int hos_sandbox_exit_code(void);
/* (game_main, once the log is open) what hos_sandbox_start did, into the log */
void hos_sandbox_log(void);
/* whether files and folders are confined (Linux: Landlock; Windows: the AppContainer), and whether the network is closed
   (Linux: seccomp; Windows: a container with no capability). A player's script mod starts only with both: host/hos_main.c
   tells the game side so (game/game.h game_set_confined) */
int hos_sandbox_confined(void);
int hos_sandbox_network_closed(void);
/* whether a player's script mod may start: both of the above and, on Linux, Landlock ABI 9 or later (below it the session
   bus and the user's other local services stay reachable: host/sandbox_plan.h sbx_lets_scripts). host/hos_main.c tells the
   game side (game/game.h game_set_confined) */
int hos_sandbox_lets_scripts(void);
#ifdef _WIN32
/* (Windows, any time: before hos_sandbox_start too) whether this process runs inside an AppContainer: the confined game the
   broker started, or one a host such as the Test Farm's put there */
int hos_sandbox_in_container(void);
#endif
