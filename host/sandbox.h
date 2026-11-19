/* (longshot) The process sandbox (docs/dev/reference/sandbox.md): Linux's in host/sandbox_linux.c, Windows' a stub with its design in
   host/sandbox_windows.c. HOS_SANDBOX: unset or 1 confine where the kernel can, 0 off, strict refuse to start unconfined */
#pragma once

/* (Linux main(), before SDL, the sound or Vulkan start a thread) the broker started, then the process confined: 0 go on
   (confined or not, the log says), -1 HOS_SANDBOX=strict could not confine it: main() ends the start */
int hos_sandbox_start(int argc, char **argv);
/* (game_main, once the log is open) what hos_sandbox_start did, into the log */
void hos_sandbox_log(void);
/* whether files and folders are confined (Landlock), and whether the network is closed (seccomp) */
int hos_sandbox_confined(void);
int hos_sandbox_network_closed(void);
