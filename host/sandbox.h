/* (longshot) The process sandbox (docs/dev/reference/sandbox.md): Linux's in host/sandbox_linux.c (Landlock and seccomp, in this
   process), Windows' in host/sandbox_windows.c (this process starts the game again in an AppContainer and stays outside as its
   broker). HOS_SANDBOX: unset confine while a script mod is on, 1 always, 0 never, strict always and refusing to start unconfined */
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
   (Linux: seccomp; Windows: a container with no capability). A player's script mod starts only with both (host/hos_main.c
   sandbox_lets_scripts) */
int hos_sandbox_confined(void);
int hos_sandbox_network_closed(void);
