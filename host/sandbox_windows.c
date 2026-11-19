/* (longshot, Windows) The process sandbox's place on Windows: not built yet. The game runs unconfined there, and says so once
   in its log. docs/dev/reference/sandbox.md#windows has this note for players.

   The design (spike S7, spec 12.2):
   - An AppContainer, not a Less Privileged AppContainer (LPAC): an LPAC loses the GPU driver's and the audio stack's
     registry and device access that ALL APPLICATION PACKAGES are given, which Vulkan ICDs and WASAPI rely on.
   - The game relaunches itself into it at its first instructions, as the crash window's helper is started
     (host/hos_crash_dialog.c spawn_exe): CreateAppContainerProfile("Longshot.Game") once, then CreateProcessW with
     PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES and no capability (no internetClient: no network), the first process
     waiting for the second and passing on its exit code, so a launcher that waits for the game sees the same thing.
     The farm already runs the game in an AppContainer (#544, Beanstalk's), headless.
   - Files: the AppContainer's SID is granted read and execute on the game folder and modify on the user folder
     (%APPDATA%\Longshot, the launcher's --user), the game folder's cache\, logs\, bug-reports\ and modcache\, and the
     NVIDIA and AMD shader caches (%LOCALAPPDATA%\NVIDIA\DXCache, \GLCache, %LOCALAPPDATA%\AMD\VkCache), by ACLs the launcher
     sets at install (the game cannot grant itself access from inside). Issue #1118 is the farm's write-permission check that
     fails today; it is the first thing to settle.
   - The broker: the first process (outside the container) becomes the broker, the second talks to it over a named pipe
     whose DACL names the container's SID only: Discord's pipe (\\.\pipe\discord-ipc-N, which an AppContainer cannot open),
     the crash report's curl, ShellExecuteW for links and folders.
   - Untried inside an AppContainer (S7): Vulkan on each vendor's driver, WASAPI output and capture, HID pads through SDL
     (the raw input and hidapi device interfaces), overlays (Steam, Discord, RTSS) that inject into the process, and a game
     folder on exFAT, which has no ACLs to grant. Beanstalk's sandbox check, with a window, audio and pads, settles them.
   Until then HOS_SANDBOX is read on Linux only. */
#ifdef _WIN32
#include "sandbox.h"

int hos_sandbox_start(int argc, char **argv) {
    (void)argc, (void)argv;
    return 0;
}
void hos_sandbox_log(void) {
    void hos_log(const char *fmt, ...);
    hos_log("sandbox: not on Windows yet (an AppContainer relaunch is the plan: docs/dev/reference/sandbox.md): the game is not confined");
}
int hos_sandbox_confined(void) { return 0; }
int hos_sandbox_network_closed(void) { return 0; }
#else
typedef int sandbox_windows_unused;   /* (Linux: host/sandbox_linux.c) */
#endif
