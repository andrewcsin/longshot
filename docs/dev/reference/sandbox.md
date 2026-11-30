# The process sandbox

The builder confines the game it starts, every run: the game can read the game folder, write its own folders and
files, and nothing else of your home folder; it has no network of its own and opens no controller itself. On Linux the
builder applies Landlock between its fork and the game's exec, and the game adds its seccomp filter; on Windows the
builder starts the game in an AppContainer ([below](#windows)). A mod that finds a bug in the script interpreter, a
hostile file, or a bug in the game's own parsers then wins a process that can touch only Longshot's folders and can
send nothing anywhere but where a mod you installed declares it may. What the confined game cannot do itself, the
builder does for it, with its own checks ([below](#what-the-builder-does-for-the-game)). There is no broker process on
either system. Why, and what it is for: the Modding API spec, section 12.2.

**When it is on**: every run of the game, with mods or none, wherever the system allows it. Not the builder's
`--prepare-shaders` run, which runs no game, nor the builder's `mod ...` commands. A step the system refuses leaves the
run unconfined on Linux (a kernel without Landlock), and the log says which; on Windows the game then does not start,
and its error output says which (only `HOS_SANDBOX=0` runs it unconfined).

The game side does not take the host's word for more than it said: `host/hos_main.c` tells it, once the log is open,
whether files and the network were both confined and, on Linux, the local services too (Landlock ABI 9, kernel 7.1, or
below it [the private folders](#the-private-folders): `host/sandbox.h` `hos_sandbox_lets_scripts`, `game/game.h`
`game_set_confined`), and the loader starts a player's script mod (or content module) only then, or when `HOS_SANDBOX=0`
turned the sandbox off; otherwise it leaves it unstarted and says why in the Mods tab and the log (the log's line, and
`hos_sandbox_held_why`, name what to change). Mods of files alone (textures, content packs, cheats) and the system
mods embedded in the program load either way.


## Who starts the game, and how long it lives

The builder is Longshot (`Longshot.exe`, `Longshot`): it is the program a player starts, and the only one that
starts the game process (`builds/<build>/longshot-game[.exe]`). Started any other way, the game process says so
and ends before anything of it runs ([build](build.md#only-the-builder-starts-the-game)). The game ends with the
builder: `PR_SET_PDEATHSIG` on Linux, the builder's kill-on-close job on Windows, and the channel's end closing.

**Who confines it: the builder, on both systems.**

- **Linux**, from Landlock ABI 1: the builder finds the folders and files and makes the rules
  (`builder/crates/build-core/src/sandbox_linux.rs`, a port of `host/sandbox_plan.h`'s rules), adds them to a ruleset
  before it forks, and between the fork and the exec makes [the private folders](#the-private-folders) (below ABI 9),
  sets `no_new_privs` and restricts the child to the ruleset. The game is told the ABI in its channel's `hello`
  ([build](build.md#the-games-channel-to-its-builder), `start.landlock`), checks with the kernel that it is confined (the
  root folder is refused to it), and only adds its seccomp filter. A
  start the builder could not confine (the log says why) leaves the game's files open, and a player's script held.
- **Windows**: the builder runs the game's program once for its plan alone, then starts the game in its AppContainer
  and serves it its files and pads ([below](#windows)).

`HOS_SANDBOX=0` leaves all of it off.

## Turning it on or off

`HOS_SANDBOX`, **in the real environment only**. Neither `longshot_env.txt` nor the file `HOS_ENV_FILE` names can set it:
a run the sandbox confined must not be able to turn the next run's sandbox off by writing a file.

| Value | What happens |
|---|---|
| unset, `1` (or `on`, `true`, `yes`) | The builder confines the game as far as the system allows, every run; on Linux the game starts anyway when it cannot (the log says what was not confined), on Windows it does not. A player's script mods start only when both files and the network were confined (Linux: Landlock and seccomp, and the local services out of reach: Landlock ABI 9, or below it the private folders; Windows: an AppContainer with no capability): a kernel with no Landlock, one older than 7.1 that refuses user namespaces, or a container that refuses seccomp, holds them, and the log says which part failed and what lets them. |
| `0` (or `off`, `false`, `no`) | The builder never confines the game, and a player's script mods run with everything your user can do. For debugging: a tool that must reach the game's process, a `LONGSHOT_TRACY` build's profiler (which also leaves the network open on its own). |
| `strict` | Confines every run, and the game refuses to start unless both files and the network could be confined. |

The log says, near its top, what was done: one `sandbox: allowed ...` line per rule with its rights (`r` read, `l` list,
`w` write, `x` run, `c` create, `i` device ioctls, `s` reach a socket, `S` make one), then what stays open on this kernel,
then `sandbox: confined` or what was not.

A mod's author runs it under the rules players run it under: the sandbox is the default. Nor can `longshot_env.txt` set
the variables the builder sets for the confined game (`LONGSHOT_BUILDER_PIPES`, `LONGSHOT_PADS_FD`, `LONGSHOT_FILES_FD`,
`LONGSHOT_NUP_HANDLE`, `LONGSHOT_CRASH_BLOCK`, and any `LONGSHOT_SANDBOX_*`; `HOS_ENV_FILE`'s file cannot either) or the
control bridge's (`HOS_CONTROL*`). Those are only what the game needs before its channel's `hello`: everything else the
builder decided (the settings file, the confined game's user folder, its sandbox notes, what it must read, the Landlock
ABI and the private folders' status) is said in `hello`'s answer ([build](build.md#the-games-channel-to-its-builder)),
never in the environment.

**When something stops working only with the sandbox on**, run once with `HOS_SANDBOX=0`: if that fixes it, the game needs
a folder, a file or a device the rules do not give. Report it with both logs.

## What is confined

**Files**. Everything not listed is denied, for reading as well as writing. Two kinds, on both systems:

- **The player's files are the builder's roots**: no rule (Linux) or ACL (Windows) names them; when the system refuses
  the game, the builder opens them for it as the player, under the roots' rules (`build_core::files_rules`;
  [the files slot](#the-files-slot), [Windows](#windows)). One list for both systems (`files_rules` `GAME_SUBDIRS` and
  `USER_SUBDIRS`; the paths in `/` form, `\` on Windows):

  | Read (and listed) | Written (made, removed, renamed in) |
  |---|---|
  | the game folder (never written: not `longshot_env.txt`, not `bin/`, not `image.bin` or the game files' index `longshot_romfs.idx`, not `longshot_version.txt`, not `system_mods/` or `mods/`) | the game folder's `cache/` (the pipeline caches, the button prompts), `logs/` (the diagnostic files a switch writes; the run's log is the builder's), `modcache/`, `perf_pending/`, `perf_sent/`; in an organized game folder (#2708: its image in `data/`) the logs and summaries are `diagnostics/logs/`, `diagnostics/perf_pending/` and `diagnostics/perf_sent/` instead, the rest where they are. Not `bug-reports/`: the crash records and the Bug report are the builder's |
  | your `.nup`, wherever it is, read alone: the game reads its files in place from it ([the game files' index](../../../host/romfs_index.h); its path is taken from the index's header before the game opens it) | the renderer's shader store, which every game folder shares (`~/.cache/longshot/shaders`, `%LOCALAPPDATA%\Longshot\shaders`, or `LONGSHOT_SHADER_STORE` when it names a narrow folder) |
  | `--romfs`, the image; the profile's `mods/` (its manual mods) and each `LONGSHOT_DEV_MODS` folder (the development mods); the mod store's `blobs/` and `versions/`; the profile's `trust.json`, read alone (made first when missing: the unsafe tier's grants and the code the player accepted, which the launcher or an unconfined game writes and the builder only narrows, [below](#the-trust-file)) | in the user folder (`--user`, else `~/.local/share/longshot` or `%APPDATA%\Longshot`, the place an older build's `user/` is moved to before the sandbox starts): `save/`, `save-work/` (the saves' work copies, their locks and journals), `temp/`, `cache/`, `nfc/`, `recordings/` (input recordings), `logs/`, `modcache/`, `modstore/` (the script mods' data and settings). The user folder itself is only listed: the launcher keeps its own `launcher/` there (settings, builds, toolchains), which the game neither reads nor writes. When the user folder is the game folder's `user/` (a folder, or a link to it), it is served as a user folder all the same, under its real path and the link's: never the game folder's `user/` written whole. No written root is at or above the game folder, or holds the program's files, whatever named it (`served_roots`' guard): the game folder itself is written nowhere. With a launcher profile (`LONGSHOT_PROFILE`), its `saves/` folder's `save/`, `save-work/` and `modstore/` (the mods' per-save data) the same, the folder itself listed |
  | a launcher profile's `settings/` (the builder writes its file: `settings_write`) | without a profile, the settings' own folder (the game folder's `settings/`, `config/` in an organized folder), where the game writes its settings file beside itself and moves it over (a profile's `settings/` is only read: the builder writes its file and keeps an unreadable one, and makes the folder's one-time moves before the start, [below](#what-the-builder-does-for-the-game)); single files, written whole, never removed: the mods' items journal `longshot_mod_items.txt` in the user folder, `mouse_sens.txt` there, the game folder's `language.txt` (`config/language.txt` in an organized folder), each with its stand-in `<file>.hosnew`, which the game writes and moves over it (`host/hos_atomic_file.h`; `files_rules` `STAND_IN`) |
  | | the NFC tags (`LONGSHOT_NFC_DIR`; `~/.local/share/longshot/nfc`, `%LOCALAPPDATA%\Longshot\nfc`); the folders of diagnostic switches set in the real environment (`RX_VK_SHOTS`, `HOS_PROFILE_DIR`, `RX_VK_FRAME_LOG`'s, the dumps'), never the home, the root or a system folder |

- **What the system's libraries open themselves** keeps a rule (Linux: Landlock's; Windows: [an ACL](#what-keeps-an-acl)):
  the game's code does not open these, the libraries it loads do, and no layer of the game's reaches their calls.

  | Read (and run) | Written |
  |---|---|
  | the system: `/usr`, `/lib*`, `/bin`, `/opt`, `/etc` (read only), `/nix/store`, Flatpak's `/app`, Steam's runtime (`/run/host`, `/run/pressure-vessel`) | the drivers' shader caches: Mesa's and NVIDIA's of the game's own (`~/.cache/longshot/mesa`, `~/.cache/longshot/nvidia`, which the game names in `MESA_SHADER_CACHE_DIR` and `__GL_SHADER_DISK_CACHE_PATH` when neither you nor Steam named one; else the one named), AMDVLK's (`~/.cache/AMD/VkCache`); Steam's `STEAM_FOSSILIZE_DUMP_PATH` |
  | `/sys`, `/run/udev`; `/proc` (written only where the kernel lets your user, such as a thread's name; other processes' memory and environment are refused) | a private `/tmp/longshot-<uid>`, which the game gets as `TMPDIR`; `/dev/shm` when Steam started the game (its overlay) |
  | the program's own files, each alone (the executable and the shared objects beside it: `longshot_vk.so`, `game.so`, `renhdrum.so`, which `ld.so` and `dlopen` map; not the game folder they are in, which holds its logs, caches and saves too) | |
  | the Vulkan drivers and layers the system, `~/.local/share/vulkan`, `~/.config/vulkan` and the `VK_*` variables name, and the folders their libraries are in (the Steam overlay's, MangoHud's); MangoHud's and vkBasalt's settings | |
  | `LD_LIBRARY_PATH`, `LD_PRELOAD` and its folders; Steam's `linux64`, `ubuntu12_*` and runtime, when Steam started the game | |
  | X11's cookie, PulseAudio's cookie, PipeWire's and ALSA's settings, `~/.drirc` | |
  | `RX_VK_DLSS_DIR` when it holds DLSS's runtime; `~/.local/share/longshot/ngx` | |

A launcher profile (`LONGSHOT_PROFILE=<p>`, [profiles](profiles.md)) needs no rule of its own: the builder reads the
profile before the sandbox looks, so `<p>/mods/` is read, `<p>/saves/` is the saves' folder (host/save_dir.h: its
`save/`, `save-work/` and `modstore/` written, itself listed), `<p>/settings/` holds the settings file (the folder read alone: the builder writes the
file, `settings_write`), `<p>/profile.json` is the list (read alone: its switches, order and grants are the builder's to write, the channel's `set_mods`), and `<p>/trust.json` is the trust file (read; the builder
narrows it): roots, one table on Linux and on Windows. Nothing else of `<p>` is served, nor ruled (`tests/test_sandbox_profile.py`). Without a
profile the settings' folder is the game folder's `settings/`, and there is no list, no trust file and no mods folder to grant. The source mods' store (the builder cache's
`mods/`) has no switch naming it yet, so it has no read grant: a confined game could not read a source mod there.

**Devices**, by class, with their ioctls: the GPU (`/dev/dri`, NVIDIA's nodes, `/dev/dma_heap`, `/dev/udmabuf`) and sound
(`/dev/snd`). `/dev/null`, `/dev/zero` and the random devices are written with no ioctl. Never a terminal (`TIOCSTI` types
into it) and never `/dev/uinput` (a keyboard of the game's own). Of single nodes, NVIDIA's and `/dev/udmabuf` alone.
**No controller**: not `/dev/input`, not USB (`/dev/bus/usb`), no `/dev/hidraw*`. The builder reads the pads and the
Steam Deck's own motion sensors ([below](#what-the-builder-does-for-the-game)).

**Sockets** (Landlock ABI 9; below it, the same list through [the private folders](#the-private-folders)): the Wayland,
X11, PipeWire and PulseAudio sockets (also where `PULSE_SERVER` or `PIPEWIRE_REMOTE` names one, as in Steam's runtime),
the system log and nvidia-persistenced. Not the session bus ([below](#the-session-bus)) or the system bus, not another program's (a mod's local IPC is the builder's), not ssh-agent's or
gpg-agent's, not anything else in `$XDG_RUNTIME_DIR`. With the Headset row on, also the OpenXR runtime's one socket
([below](#a-headset)).

**The network** (seccomp, on every kernel): a socket can be made for local connections (`AF_UNIX`: the window's and the
sound's servers, the builder's pads) and udev's events (`AF_NETLINK`), nothing else: no IPv4, no IPv6, no raw packets, and no `io_uring` (whose sockets would get past the
filter). From ABI 4 Landlock also refuses TCP through a socket the game was handed already open.

The filter is installed with `SECCOMP_FILTER_FLAG_SPEC_ALLOW`: a kernel before 5.16 would otherwise turn on the Spectre
v4 mitigation (SSBD) for every filtered thread, a cost on every game thread with nothing to protect here. A kernel before
4.17, which knows no such flag, gets the filter without it.

**The kernel's riskier corners** (the same filter, applied after the private folders' namespace is made): no namespaces
(`clone` and `unshare` with a namespace flag, `setns`;
`clone3`, whose flags the filter cannot read, answers "not there", and the C library falls back to `clone`). A user
namespace would make the game root of a network of its own, and so reach netlink's nf_tables and the rest of the kernel's
root-only code. Nor `userfaultfd`, the keyrings (`keyctl`, `add_key`, `request_key`), `perf_event_open`, `bpf`, `ptrace` or
`process_vm_readv` or `process_vm_writev` (another process's memory, which Yama alone would gate), which the game does not use (`HOS_WATCH`'s data breakpoints are `perf_event_open`'s: they need `HOS_SANDBOX=0`). `ptrace`
is Landlock's to scope too; the filter refuses it where Landlock is missing as well. Nor `execve` or `execveat`: once started, the game runs no program (its restart, its browser's opens and its
performance summaries are the builder's, over the channel; its clipboard is its window's, SDL's; a driver it loads is
`dlopen`'s `mmap`, not `execve`). The crash record's reads of the game's memory are the builder's, from outside
([crash window](crash-window.md#how-it-runs)). `personality` and `socketpair` stay, which reach nothing new.

## What stays open

Landlock grew with the kernel. On an older one the game is still confined, with these left open (the log lists the ones
that apply):

| Landlock ABI (kernel) | What it adds | Before it |
|---|---|---|
| none | | files and folders are not confined: the game can read and write what your user can. The network is still closed. |
| 1 (5.13) | files and folders | |
| 2 (5.19) | renames between folders | such a rename is refused in the libraries' written folders (the player's files are the builder's to rename on every ABI) |
| 3 (6.2) | truncation | a truncate by path (`truncate(2)`) is not seen by Landlock: the game's seccomp filter refuses it below 3 (`EACCES`), and the game's file layer asks the builder, which truncates only in a written root; `ftruncate` of a file already open for writing is the game's (a file of the libraries' written folders, or one the builder opened) |
| 4 (6.7) | TCP | TCP through a socket handed in already open |
| 5 (6.10) | device ioctls | ioctls on the devices above go unchecked |
| 6 (6.12) | signals scoped | signals to your other processes |
| 8 (7.0) | every thread at once | (the builder confines the game before its exec, one thread, so nothing is missed) |
| 9 (7.1) | pathname sockets, and abstract ones scoped | **the session bus and every local service of yours**: a confined game could ask one that is not confined (a file manager, `systemd --user`) to act for it. Below 9 the game hides them behind [the private folders](#the-private-folders) instead, and a player's script mods run. Only where the system refuses the user namespace those need are they held (the log and the Mods tab say why and what lets it; `HOS_SANDBOX=0` runs them unconfined, the player's own choice); the game itself, its system mods and mods of files alone run either way |

On every ABI, Landlock leaves a file's metadata alone: `chmod`, `chown`, `utimensat` and the extended attributes
(`setxattr`) of a file the game can name are not checked, so a confined game can change the mode, times or attributes
of a player's file it cannot write (never its contents).

Abstract sockets are scoped from ABI 9, or from ABI 6 when the private folders are in place: with every pathname socket
open (below 9, no private folders) the scope would break obs-vkcapture (which captures through an abstract socket) for
little. Where it is scoped, obs-vkcapture does not reach OBS from a confined game, and X11 is reached through
`/tmp/.X11-unix`'s socket rather than its abstract address. xcb does not fall back on its own here: it tries the
abstract address first and takes the path only on "not there" or "refused", not the scope's "not permitted". So the
game is given `DISPLAY` in its path form (`:0`, `:0.0` or `unix:0` becomes `/tmp/.X11-unix/X0`, when that socket is
there; the log says so). Without it the game has no X server, even on Wayland, and NVIDIA's Vulkan driver then runs its
EGL core (`libnvidia-eglcore`) instead of its GLX one, at about 1.8 times the renderer's recording CPU.

SteamOS 3.8 runs 6.16 (ABI 7): files, devices, signals and TCP are confined there, and the private folders hide the session
bus and the other local services (SteamOS lets a user make a user namespace, and Steam's pressure-vessel lets the game
make one inside its own), so a player's script mods run; abstract sockets are scoped too (ABI 6 and later).

**Open on every kernel**, because the window and the sound need a way into a server that is not confined:

- **X11**, when the game draws through it (not Wayland): XTEST can type and click into your other windows, and another
  window's picture can be read.
- **PulseAudio**: a client can ask the server to load a module, and some modules write files or listen on the network
  (PipeWire's pulse server refuses most).
- **PipeWire**: a client sees your other streams and can record them (the microphone, a screen share).
- The kernel itself, through the GPU's driver and the devices above, and `/proc` (other processes' command lines; and
  written where the kernel lets your user, so the game could raise another of your processes' `oom_score_adj`, making it
  the first an out-of-memory stop ends).
- **Under Steam, `/dev/shm`**, for the Steam overlay: the Steam client's own shared memory is there too (and JACK's, when it
  runs), and the game could change it. Started by anything else, `/dev/shm` is closed.
- **With the Headset row on, the OpenXR runtime's service** (Monado's, WiVRn's): the game may ask it whatever any client
  of its socket may (the OpenXR calls, and the service's own control messages), and the service is not confined.
- **A shader cache other programs share**: AMDVLK's `~/.cache/AMD/VkCache`, and Mesa's or NVIDIA's when you or Steam
  named one (`MESA_SHADER_CACHE_DIR`, `__GL_SHADER_DISK_CACHE_PATH`; Steam's is the game's own folder of its shader
  pre-caching). A game taken over could plant an entry there that another program's driver reads. Mesa's and NVIDIA's
  are otherwise the game's own (above).

## A headset

With the **Headset** row on (`headset=1` in the settings file, read as the renderer reads it: [headset](headset.md)), the
game reaches the active OpenXR runtime, and only it. With the row off not a rule changes. The runtime is found as the
OpenXR loader finds it on Linux: `XR_RUNTIME_JSON` alone when it is set; else the first of `$XDG_CONFIG_HOME` (`~/.config`),
each folder of `$XDG_CONFIG_DIRS` (`/etc/xdg`) and `/etc` (the system loader's own; a loader built for `/usr/local` may
look elsewhere) whose `openxr/1` has `active_runtime.<arch>.json` (newer
loaders) or `active_runtime.json` (both, when both are there). A link is followed to its target (WiVRn's Flatpak links
`~/.config/openxr/1/active_runtime.json` into `/var/lib/flatpak`), as the loader does before it reads `library_path`.

| Given | Rights | Why |
|---|---|---|
| the manifest (a link's target), a file with a `library_path` (a folder is never given) | read, alone | the loader reads it |
| the folder of its `library_path` (relative: against the manifest's folder; a link: its target's) | read and run | the loader loads the runtime's library; never the home, the root or a system folder itself (a bare name is the system's search, read already) |
| the runtime's socket, by its library's name, when it is there | reach (Landlock ABI 9; below it, bound back into [the private folders](#the-private-folders)) | the runtime's library talks to its service through it |

| Runtime (library) | Socket | Read in |
|---|---|---|
| Monado (`libopenxr_monado.so`) | `$XDG_RUNTIME_DIR/monado_comp_ipc` | Monado's `src/xrt/ipc/client/ipc_client_connection.c` (a pathname socket, `XRT_IPC_MSG_SOCK_FILENAME`, `monado_comp_ipc` in its `CMakeLists.txt`) |
| WiVRn (`libopenxr_wivrn.so`) | `$XDG_RUNTIME_DIR/wivrn/comp_ipc` | WiVRn's `server/CMakeLists.txt` (it builds Monado with `wivrn/comp_ipc`) |
| any other | none | |

Not given: the rest of `$XDG_RUNTIME_DIR` (not the socket's folder), `/dev/shm` (Monado's service makes its shared memory
there and hands it to the game as a file descriptor over the socket), the OpenXR API layers' folders (an API layer in
the home is not seen), and anything more for SteamVR: its client's source is not open, so it gets its manifest and its
library's folder alone, and until it is run confined it needs `HOS_SANDBOX=0`. Start the runtime's service before the
game: a socket made later is not reached. The confined game also starts no process (Linux: seccomp refuses `execve`;
Windows: `PROCESS_CREATION_CHILD_PROCESS_RESTRICTED`), so a runtime whose client starts its own service from the game
does not start: SteamVR's client starts `vrstartup` when SteamVR is not running, and that start fails without a word.
When the runtime cannot be reached the log says so (`vk: headset: with the sandbox on the game starts no process ...`).
With the sandbox on, quit and start the game after turning the row on: a restart
from the Insert menu keeps the rules of the run before.

The row is in the settings file, whose text the confined game hands the builder to write: a run taken over can turn it
on for the next run. What
is given is still only the active runtime the player installed, and its socket only while its service runs.

Each grant writes its `sandbox: allowed ...` line, ending `(Headset)` (below ABI 9 the socket shows as its
`sandbox: bound back` line instead); what is not given writes a `sandbox: Headset: ...` line (no runtime found, a
manifest, a library or a socket not there, a manifest that is not a file with a `library_path`, a library in a folder too
wide to give). `build_core::sandbox_linux` `openxr_runtime` finds them, `openxr_socket` holds the table above, and its Rust tests
check both. On Windows nothing is given yet ([below](#windows)).

## What the builder does for the game

What the confined game may not do itself the builder does, as you, with its own checks: there is no broker process
on either system. The game asks over its channel to the builder ([build.md](build.md#the-games-channel-to-its-builder):
`game/game.h`'s `game_builder_*`, `build_driver::channel`), or, for what is asked too often for that channel, over a
connection of its own the builder made for the run (the pads; on Windows the files too). The game never names a path
the builder then trusts: each op holds what it is given to its own rule.

- **The game's log**: at every start but a `--prepare-shaders` run the builder turns the runs before over
  (`longshot_log.txt` to `.1.txt` ... `.4.txt`), makes a fresh `longshot_log.txt`, and copies everything the game
  writes to its standard error into it, a line at a time without your home folder and user name (`crash::redact`; the
  game logs raw, and a line is redacted whole even when it came in two writes), and to the standard error the
  builder was given (a terminal, the launcher's file, a pipe you chose; not `/dev/null` or Steam's own log pipe)
  (`build_core::game_log`). A run's log is capped at 64 MiB: its first 48 MiB, a line saying how much was cut, and its
  last 8-16 MiB, kept on disk as it comes (`longshot_log.tail.txt` and `longshot_log.tail.old.txt` in the profile's `builder/logs`, a folder nothing grants the game, joined on when the game ends, or at
  the next start after a run that did not end cleanly). The game opens no log of its own, and is not told where it is.
- **Opening a link or a folder** (the Insert menu's Save my pipeline list: its folder and its issue): the `open` op
  (`build_driver::game_ops`). https links under the issue address the version's stamp names (`crash_issue=`) and Longshot's
  own pages (no `.` or `..` segment after the prefix, plain or percent-encoded, and no encoded separator); folders and
  `.txt`, `.json` and `.log` files under the game folder's `logs/` and `bug-reports/` (an organized folder's
  `diagnostics/logs/` and `diagnostics/bug-reports/`), links followed first, so one pointing out of them is refused. A
  file is opened without following a link, checked to be the one checked, and copied under a name of the builder's
  (`open-N.txt`) into a folder of its own (`$XDG_RUNTIME_DIR/longshot-open-*`, Windows' `%TEMP%`), which the system's
  opener (`xdg-open`, `ShellExecuteW`) is handed, so a link swapped in after the check is never opened; that folder keeps
  the last 4 copies and is removed when the run ends. A folder is walked again with no part a link (Windows: and its
  own name has no `.`), but the file manager opens it by its path later: a link swapped in that window can show the
  game another folder, never run a program. One a second; a refusal does not count.
- **Mods' network and local IPC** (`longshot/net`, `longshot/ipc`, spec 9.4; [net-engine.md](net-engine.md)): the game
  asks for a channel of its own (`net_channel`), one at a time, and the builder runs mods' network engine on it
  (`builder/crates/net-broker`, `build_driver::net`), on a thread of its own: every grant, origin, address rule, pin and
  limit is checked there, and each grant the game sends is held to what its mod's own manifest (`mod.toml`, in
  a folder or a package) requires (an optional permission is never in the bound: its yes is
  `profile.json`'s). The bound is the manifest of the copy the game's loader would load, for a mod switched on in
  the builder's own copy of `profile.json` (taken at the start, changed only by its `set_mods`; `modtool::loading_mods`),
  and only the network permissions the player confirmed in the builder's own window, kept in `trust.json`'s `"net"`
  ([net.md](../../modding/net.md); asked at the game's `set_mods` and at the first grant of a loaded mod not confirmed
  yet, one question at a time, each mod once a run, `build_driver::net_ask`; a `LONGSHOT_DEV_MODS` mod confirmed by the
  developer's environment): a disabled, held or unconfirmed mod, or an id two copies claim, gets nothing, and a
  system mod's comes from the program (`api::system_manifests`). Whatever mod numbers the game sends, the engine keeps at most 256
  grants and 64 connections together. A local endpoint (the Discord status's socket, for system/discord) is opened only
  when it is one a mod this build ships declares ([ipc.md](../../modding/ipc.md)). A confined game never runs the engine
  itself: with no builder, a mod's connection is refused as `unavailable`. (A run with no builder's channel runs the
  same engine in-process, `host/net_engine.c`.)
- **Performance summaries** (the launcher's *Send performance statistics*): `gpu/vk/perf_report.cpp` hands the summary's
  file to the builder (`MkwVkHost.builder_perf_send`: the `perf_send` op), which checks that it is a `.json` file
  directly in the game folder's `perf_pending/`, reads it without following a link and posts its own copy with the
  system's curl to the stamp's `perf_reports=` address (`crash::post`): https only, no redirect, at most 1 MiB, one at a
  time, 64 a run. The answer's status decides what the renderer keeps.
- **Saving a file in Downloads** (the Insert menu's *Save my pipeline list*): the renderer hands the zip to the builder
  (`MkwVkHost.builder_save_download`: the `save_download` op) as a file of the game's own, never a path: on Linux a memory
  file beside the request's frame, on Windows a temporary file's handle the builder duplicates out of the game's
  process. The builder saves it in the Downloads folder your desktop names (`user-dirs.dirs`, else `~/Downloads`;
  Windows `%USERPROFILE%\Downloads`; else your home folder), under a name of Longshot's only (`longshot-<letters, digits,
  -, _ and .>.zip`), never over a link (it writes `<name>.new` fresh and renames it), at most 64 MiB, one every 2 s and
  16 a run, then opens that folder. The report is copied to the clipboard by the game itself, through the window's own
  server.
- **The Bug report** (the Insert menu's Gameplay tab): the `bug_report` op (`MkwVkHost.builder_bug_report`). The game
  sends what only it knows (its version, the GPU and its driver, the settings changed) and the picture of its frame,
  written into its own temp folder, as `save_download`'s file goes. The builder writes `bug-reports/<date>_<time>/` in
  the game folder (`build_driver::bug_report`: this PC, where the player is from the log's last `map:` line, the
  switches the game was started with, both logs redacted) and opens the folder. One every 2 s, 16 a run.
- **The trust file**: the `trust` op narrows it ([below](#the-trust-file)).
- **The settings file**: the profile's `settings/settings.toml` is written by the builder (`settings_write`: the
  builder's own path for the profile it plays, never one the game names; the text alone, UTF-8 with no NUL, at most
  512 KiB; written beside itself, flushed and renamed over). The game's settings code uses it whenever its file is that
  one and the builder serves the op (`game/crates/longshot-game` `builder_link::settings_write`), and writes any other
  file itself. `{"keep": "unreadable"}` alone copies the file as it is to `settings.toml.unreadable` (a file the game
  could not read, kept before the next write replaces it). So the game needs no write access to the profile's
  `settings/` folder, and has none on either system: it is read alone. The folder's other writes are the builder's
  before the start (`build_core::settings_folder`): the folder made, an older `settings.ini` at the profile's top moved
  into it once, and a game folder's `longshot_options.ini` from before copied once to `settings/settings.ini` when the
  profile has no settings yet; the builder then tells the game its file in `hello` (`start.settings`), and the game
  chooses, moves and copies nothing (`host/options_path.c`). Without a
  profile the game folder's `settings/` stays written: its file is the game's own to write. The single files the
  game writes while it runs keep their narrow grant, written in place, nothing made or removed beside them: the
  profile's `profile.json` (the Mods tab's list, the mods loader), the mods' items journal (`longshot_mod_items.txt`,
  the items service) and `language.txt` (the Game language row).
- **The crash record** is the builder's ([crash window](crash-window.md#how-it-runs)): it hands every game a crash
  block (`LONGSHOT_CRASH_BLOCK`: Linux a memory file's descriptor; Windows a mapping and two events, in the confined
  game's handle list) that a crashing game fills with numbers and waits on, and reads the game's stacks and modules from
  outside (Linux `process_vm_readv` of the stopped game, its parent's; Windows through the process handle it holds).
  The game writes no file for it. On Windows, with `HOS_CRASH_MINIDUMP`, the builder also takes the minidump as the
  game crashes, once a run at most, into a folder of its own the game is never granted
  (`%LOCALAPPDATA%\Longshot\sandbox\dumps`), and only for a crash's exception code, from the exception and context
  the game copied into the block (`MiniDumpWriteDump` with its filter: no extra memory, no module's data, code,
  CodeView or misc records, the crashing thread's stack alone; its writes come through the builder, and the first that
  would pass 64 MiB stops the dump, which is deleted). Accepted: dbghelp still reads the hostile process's memory to
  write it, and to walk its stack. It is then copied to `bug-reports/local-only/` with its `.outcome.txt` (each file
  made new, never through a link), which `crash::store::name_dump` names after the record. Local only, never sent.
- **The controllers**: the builder reads them, with SDL3 loaded at run time (`build_core::pads`: `SDL3.dll` beside the
  builder, else beside the game's program; Linux `libSDL3.so.0` the same, else the system's; only SDL's gamepads,
  joysticks and their events, no video), and serves the game one session of up to eight gamepads on the pads connection
  (type 12; the game's client `game/crates/longshot-game/src/builder_link/pads.rs`, which `host/hos_sdl.c`'s pad calls
  go to through `game_builder_pad*`): their buttons, six axes, motion readings and
  bounded names and kinds each poll, and the commands to turn the accelerometer and gyroscope on or off and run the
  ordinary motors (16-bit levels, at most one second). No device path, raw HID report, keyboard or mouse request is
  taken; a request that breaks the form is refused whole, before any device is touched. One connection owns the session,
  and its end closes its devices. The game keeps its mappings, dead zones, motion filtering and input merge; a failed
  exchange clears its input, and the connection is made again at most once a second (the channel's `reconnect`, 64 a
  run). The request waits up to five seconds for SDL's device opening. Raw HD haptics are not served, so the game picks
  ordinary motor vibration. The builder's SDL takes the `SDL_*` switches the game's environment has (the command's, with the
  file of switches' lines the builder put in it, `build_core::game_env`; never `SDL_DYNAMIC_API`, and from a player's
  file no path), and
  opens Valve's real pads beside Steam Input's stand-ins for their motion (`host/steam_pads.h`'s rule, ported). Linux:
  the game's end of a `SOCK_SEQPACKET` pair in `LONGSHOT_PADS_FD`; Windows: a pipe of the builder's ([below](#windows)).
  A run the builder did not confine reads its pads itself, as before, and has no Steam Deck sensors (the builder's
  reader serves a confined game alone; the log says so once when Motion controls want them).
- **The Steam Deck's own sensors** (Linux): started from Steam, SDL opens only Steam Input's stand-in pad, which has
  none, and keeps the Deck's controls on Steam's ignore list. While the game asks (its Motion controls on and no pad
  with sensors of its own; `HOS_DECK_IMU=0` never), the builder reads the Deck's state report on the controller's own
  hidraw node (`build_core::deck_imu`: Valve's protocol as SDL's Steam Deck driver has it; the sensors turned on with
  one feature report where their setting could be read first, and put back as found when the game stops asking or
  the session ends, where the builder still owns it) and hands the reading to the game in each snapshot's trailer
  (`game_builder_deck_imu`), in SDL's frame and units. The game opens no hidraw node.
- **The player's files** (both systems; Windows: [below](#windows)): see
  [the files slot](#the-files-slot).

### The files slot

The player's folders and files ([the roots' table](#what-is-confined)) are the builder's **roots** on Linux, as on
Windows: no Landlock rule names them, and the builder opens them for the game (`build_core::sandbox_linux::served_roots`;
`sandbox: allowed <access> <path> (...), served by the builder` in the log, one line a root). The game gets its end of a
third `SOCK_SEQPACKET` pair in `LONGSHOT_FILES_FD`, made again by the channel's `reconnect` (`files`) as the pads' is. When
no root can be opened or the pair made, the game is not confined (its files stay open), never confined without its
folders. A root inside a written one is none of its own (it holds it already). The rules keep the system's files, the
program's files, devices and sockets, and what the system's libraries open themselves.

- **The game's side**, `host/hos_file_linux.c`: the game's links wrap its file calls (lld's `--wrap`, build-compile's
  `LINUX_FILE_WRAPS`: `open`, `openat`, `creat`, `fopen`, `freopen`, `opendir`, `mkdir`, `mkdirat`, `rmdir`, `unlink`,
  `unlinkat`, `remove`, `rename`, `renameat`, `renameat2`, `truncate`, `mkstemp`, `mkostemp`, their large-file `64`
  names, and the fortified `__open_2`, `__open64_2`, `__openat_2`, `__openat64_2` that libstdc++'s `std::filesystem`
  calls), in the executable and in `longshot_vk.so` (its own copy): the host's C, the renderer's C++
  with its static libstdc++ and the game's Rust `std::fs` alike (`tests/test_builder_files_linux.py` links the game's
  client and checks Rust's calls are reached, the game's Rust built with its thin LTO; its link map checks that every
  file call libstdc++.a and the game's Rust leave undefined is wrapped or known). Each calls the real function
  first and asks the builder only on `EACCES` (a rename's `EXDEV` too), so an unconfined run never asks and the layer
  keeps no list of roots. A path is made whole first: relative to the working folder or the descriptor's folder,
  doubled and trailing `/` and `.` parts dropped, a `..` resolved by the system; a trailing `/` keeps its meaning (a
  folder's alone: no file made of `x/`, none removed). `stat` and `access` are not wrapped: Landlock refuses neither.
  `fopen` is `fdopen` of the descriptor given, `opendir` `fdopendir`; a served `freopen` points the stream at the
  descriptor and keeps the stream's own mode. Not reached: the system's libraries' own opens, `O_PATH` and `O_TMPFILE`
  opens, and `link`/`symlink`.
- **The builder's side**, `build_core::files_linux::Service`, its rules `build_core::files_rules`' POSIX front (paths as
  bytes, UTF-8 or not): each root's folder (a file root's own folder) opened once, links followed, and held, under its
  real spelling too (the one the layer resolves a `..` or a descriptor's folder to: Silverblue's `/home`); a request
  is `openat2` beneath its root's descriptor (`RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS`: a `..`, an absolute link or one
  leading out is refused by the kernel, whenever it was made); `MKDIR`, `DELETE`, `RMDIR` and `RENAME` open the parent
  that way and act on its one name (`mkdirat`, `unlinkat`, `renameat2`, `0` or `RENAME_NOREPLACE`); `LIST` gives the
  folder's descriptor; `STAT` is not served. The reply carries the errno the game's call sets, and an OK `OPEN`'s or
  `LIST`'s descriptor beside it. The rate is `files_rules`' (4096 at once, 2000 a second; the layer waits and asks
  again).
- **The count**: the game logs `files: <n> served by the builder, <k> refused (<when>)` when the title is left for a
  load, at the first frame in play and 60 s after it.

The messages on a connection of the builder's are `build_core::frame`'s (the game's side: `builder_link/slots.rs`, one
Rust client for every connection, its buffers its own): framed messages of at most 16 KiB, a peer
that sends a malformed frame, an empty one or a descriptor beside a request loses its connection (a descriptor goes the other
way only, beside the files' reply that gives one). Co-op does not exist yet; its
sockets will live in the builder too. The updater is the launcher's, which is not confined.

## The trust file

The profile's `trust.json` (beside its `profile.json`; the only trust file, and none without a profile) keeps the unsafe tier's grants and the code a player accepted
([unsafe mods](../../modding/unsafe.md)). The confined game can read it and never write it, so a game taken
over cannot grant itself the unsafe tier for a later start. When the loader's write of it fails, it asks the builder
(`game_host.h` `hos_trust_set`, `game/game.h` `game_builder_trust`: the channel's `trust` op), and the builder keeps only
what narrows the file: a grant taken back (`api::loader::trust::record`, `build_driver::game_ops`). Code accepted and an
unsafe grant added are refused: a confined game's yes to those lasts its run, and the Mods tab asks again at the next
start; the launcher, or a run with the sandbox off, writes the file itself. The file is the profile's the builder plays,
never one the game names; the builder writes it in place under the profile's edit lock, at most 256 a run.

## The session bus

The confined game has no session bus at all. What its play needs of it the builder asks itself, as you, for the run
(`builder/crates/build-core/src/session_bus.rs`, started by `longshot-builder`'s play once the game runs):

- `org.freedesktop.ScreenSaver.Inhibit("Longshot", "Playing")` on the builder's own connection, which holds the screen
  saver off until that connection closes, at the game's end (in a Flatpak or a Snap, the desktop portal's
  `org.freedesktop.portal.Inhibit.Inhibit("", 8, {})`, idle, the same way);
- `com.feralinteractive.GameMode.RegisterGameByPID(<the builder>, <the game>)`, and `UnregisterGameByPID` at the end, so
  GameMode's settings apply to the game when it is installed.

Neither answer is waited for: no screen saver service or no GameMode is nothing to say. What stays lost to the game: an
input method through IBus or Fcitx, the portals' other calls (the file chooser, settings such as the dark theme), the system tray, and
anything else on the bus. Below Landlock ABI 9 the bus is out of reach only behind [the private
folders](#the-private-folders); where they could not be made, a game that connects to it on purpose still reaches it
(and a player's script mods are held for it). With the private folders, `DBUS_SESSION_BUS_ADDRESS` is unset: the address
it named is hidden.

## The private folders

Below Landlock ABI 9 (kernels before 7.1) Landlock has no right for a pathname socket, so the game would reach every
socket of yours: the session bus (and through it `systemd --user`, which runs any program it is asked to), the system bus,
tmux's and screen's, ssh-agent's, an emacs server's, a container engine's. As Flatpak and bubblewrap do, the builder then
hides them in the game's own child, between the fork and the exec, before Landlock
(`builder/crates/build-core/src/private_folders.rs`; its decisions mirror `host/sandbox_plan.h` `sbx_private_*`):

1. the child (one thread, as any child of a fork) makes a user and
   mount namespace (`unshare(CLONE_NEWUSER | CLONE_NEWNS)`), maps your user and group to
   themselves alone (`setgroups` is `deny`), and makes `/` recursively private;
2. it mounts a private tmpfs (`longshot-private` in `/proc/self/mountinfo`) over **`/run`**, **`/tmp`** and
   **`$XDG_RUNTIME_DIR`** when that is under neither, each with its folder's mode;
3. it binds back into them only what the rules name there, the folders on the way made again with their modes and the
   links on the way made again: the Wayland socket (`$WAYLAND_DISPLAY`, `wayland-*`, gamescope's), PipeWire's
   (`pipewire-0`, or `$PIPEWIRE_REMOTE`'s), PulseAudio's folder (`pulse/`, or `$PULSE_SERVER`'s socket), X11's folder
   (`/tmp/.X11-unix`) and its cookie when it is there (`$XAUTHORITY`, as KDE's and GNOME's put it in the runtime
   folder), the game's own `TMPDIR` (`/tmp/longshot-<uid>`), udev's database
   (`/run/udev`), the system log (`/dev/log`'s socket in `/run/systemd/journal`), nvidia-persistenced, Steam's runtime
   (`/run/host`, `/run/pressure-vessel`), NixOS's and Guix's `/run` links, any folder a
   switch names there, and the working folder;
4. Landlock follows in the same child, then the exec: the game is not user 0 in the namespace and has `no_new_privs`, so
   the exec leaves it no capability (a game taken over cannot unmount a tmpfs to see under it); the game's seccomp filter
   then refuses every namespace call for good.

What the rules name is all Landlock lets the game read in those folders anyway (from ABI 1), so the game sees no less of
them than before: only no socket it was not given. The session bus, the system bus and every other socket there are gone
from its view, and `DBUS_SESSION_BUS_ADDRESS` is unset. With ABI 6 or later the abstract
sockets are scoped too ([above](#what-stays-open)). A socket bound back is the server's at the start: a sound server
restarted while the game runs is reached again at the game's next start.

The sockets of the runtime folder are picked from all its entries, however many it has (a folder of thousands, other
programs' leftovers, once listed `pulse/` and `pipewire-0` past the first 63 looked at: neither was granted nor bound
back, SDL fell back to ALSA and the game had no sound, `waveOutOpen failed` in its log). PulseAudio's client then says
`Failed to create secure directory (/run/user/<uid>/pulse): Permission denied`: it makes its folder when it is not
there, and the game may make nothing in the runtime folder. With `pulse/` bound back the folder is there and the line
is not written; on its own, it means the game found no PulseAudio folder, not that sound is refused.

**Whole or not at all.** The builder first does every step in a throwaway child that ends before its exec; one that
fails there leaves nothing behind, the builder's log says why (`unshare` refused, with the system's word on user
namespaces, or the step's error), and the game starts without them (the builder's `hello` says the reason, `start.private`, for the
game's held text). Only when the trial made the whole namespace is the game's own child given the plan. The game takes
the private folders as in place only when `/proc/self/mountinfo` shows their tmpfs on every hidden folder.

**A restart** from the Insert menu is the builder's (the channel's `restart`, [build](build.md#building-again-for-the-game)):
the game, sandboxed or not, runs no program, not even itself again, so the builder starts a new run, which makes its
private folders afresh.

**What stays open with them**: a socket outside `/run`, `/tmp` and the runtime folder (in your home folder: an ssh
ControlMaster's, gpg-agent's when there is no runtime folder), and below ABI 6 the abstract sockets (X11's, an old
session's IBus). A session bus whose address names a path outside those folders, or an abstract one below ABI 6, holds a
player's script mods as before.

**When they cannot be made**, a player's script mods are held, and the log's `sandbox: a player's script mod is held`
line (the same text as `hos_sandbox_held_why`, for the Mods tab) says why and what lets them:

| Why | What lets them |
|---|---|
| Ubuntu's AppArmor restriction (`kernel.apparmor_restrict_unprivileged_userns=1`, Ubuntu 23.10 and later): the namespace is made but has no capability, and its first mount fails | an AppArmor profile that lets Longshot make one, as Ubuntu ships for other programs that need it (below), or the restriction turned off: `sudo sysctl kernel.apparmor_restrict_unprivileged_userns=0` |
| `kernel.unprivileged_userns_clone=0` (Debian's older kernels, some hardened ones) | `sudo sysctl kernel.unprivileged_userns_clone=1`, and the line in `/etc/sysctl.d/` to keep it |
| `user.max_user_namespaces=0` | `sudo sysctl user.max_user_namespaces=10000`, and the line in `/etc/sysctl.d/` |
| inside a Flatpak, whose own sandbox refuses user namespaces | Longshot run outside it |
| a thread already running at the start (a library in `LD_PRELOAD` that starts one when it loads): a user namespace takes a process alone | that library left out of `LD_PRELOAD` |
| the game run as root | the game run as your user |
| a container or a policy that refuses user namespaces otherwise | the container's own setting |

Or a kernel 7.1 or newer, where Landlock closes the sockets without a namespace. `HOS_SANDBOX=0` runs script mods
unconfined, the player's own choice. No switch turns the private folders off on their own: where they can be made they
are, every run below ABI 9.

The AppArmor profile, in `/etc/apparmor.d/longshot` (with the path of your `longshot-game` executable; the log's line names it),
then `sudo apparmor_parser -r /etc/apparmor.d/longshot`:

```
abi <abi/4.0>,
include <tunables/global>

profile longshot /home/you/Games/Longshot/longshot-game flags=(unconfined) {
  userns,
}
```

**Under Steam** the game runs in pressure-vessel's own container (bubblewrap), where it can make a user namespace inside
Steam's, as it does on SteamOS; `/run/pressure-vessel` and `/run/host` are bound back whole.

The log, near its top: `sandbox: the private folders: /run, /tmp hidden ...`, then one `sandbox: bound back <path>` line
a path; or the held line saying why not.

## Windows

Every run (the same rule and the same `HOS_SANDBOX` as Linux), the builder starts the game inside an **AppContainer**
named `Longshot.Game`, with **no capabilities**: no `internetClient`, no private network, no device class of its own,
so it has no network at all. There is no broker process: the builder serves the game itself, and the game ends with it
(its kill-on-close job).

**The start** (`build_core::sandbox_windows`):

1. **The plan**: worked out by the builder, no program of the game's run first (`build_core::sandbox_windows::plan`,
   the rules; `gather`, what they are made from, found as the game's start finds it: the game folder, the user folder
   `user_dir_early` would choose, the file of switches' lines, the settings file and the profile's saves, the `.nup`
   the RomFS index names). The files the game writes at the top of folders are made first. An older build's `user\`
   in the game folder that the game would move into `%APPDATA%\Longshot` stays where it is and is used there (the
   game's own fallback): the move runs only unconfined. Its time is in the log (`sandbox: the plan took N ms`).
2. **The roots**: the plan's player's folders and files, opened by the builder to find their real paths; one it
   cannot open is said (`sandbox: not served: ...`) and left out, and a start with none of them does not start.
3. **The grants** that stay ACLs ([below](#what-keeps-an-acl)), and an older start's grant taken back.
4. **The game**, suspended, in the builder's job; its three pipes served; then let go.

**Files: through the builder, no permission changed on your folders.** The confined game holds no ACL of its own on the
player's folders. It opens a file as any program does; when Windows refuses the container (`ERROR_ACCESS_DENIED`), the
game's one file layer (`host/hos_file_windows.c`) asks the builder on its files connection (`game_builder_file`, `builder_link/files.rs`), which opens
the file as the player, checks it, and duplicates the handle into the game (`build_core::files_windows`, its rules
`build_core::files_rules` and their Windows front, `files_rules::windows`). Reads and writes on that handle are the game's own, at full
speed: only the open goes through the builder, once per file. So the game folder, the user folder and a profile's may
be on any drive the player can use: NTFS whose permissions the account may not change, FAT32 and exFAT, a USB stick.

A path is matched against the roots with ASCII letters alone folded (`build_core::files_rules::windows::under`,
`build_core::sandbox_windows::under`). NTFS also folds other letters (`É` and `é`), so a request that names a root's
non-ASCII letters in another case is refused, never widened: the checks fail closed.

The layer is Windows' file functions in the import tables of the game's modules (`CreateFileW`/`A`, `CreateFile2`,
`CreateDirectory*`, `RemoveDirectory*`, `DeleteFile*`, `MoveFile*`, `GetFileAttributes*`, `FindFirstFile*`/`FindNextFile*`/
`FindClose`; the exe, the renderer's DLL, the CRT's `ucrtbase.dll`, and each module loaded later, through `LoadLibrary*`):
the host's C, the renderer's C++ (`fopen`, libc++'s streams), the game side's Rust `std::fs` and every later caller go
through it with no list of call sites to keep. It is installed inside the container once the builder's pipes are
reached, before the log or anything else opens a file.

What the builder serves is [the roots' table](#what-is-confined), the same as Linux's (the plan's roots,
`build_core::sandbox_windows::plan`), in Windows' form: the game folder's `cache\`, `logs\`, `modcache\`,
`perf_pending\`, `perf_sent\`, `user\` (organized: `diagnostics\...`, `plan::game_subdir`); the user folder's (`--user`,
else `%APPDATA%\Longshot`) `save\`, `save-work\`, `temp\`, `cache\`, `nfc\`, `recordings\`, `logs\`, `modcache\`,
`modstore\`; without a profile the game folder's `settings\`; the shader store and the NFC tags under
`%LOCALAPPDATA%\Longshot`, made first. Your `.nup` is also inherited as a handle (below).

How a request is checked, against a confined game that may have been taken over:

- **As text first** (`files_rules::windows::decide`, then the rules' own `files_rules::decide`): a drive's or a share's whole path only, no `.` or `..`, no alternate data
  stream (`:` past the drive's), no name ending in `.` or a space, no DOS device's name in any part (`CON`, `nul.txt`,
  `COM1`...), no `\\.\` path; the longest root that holds it decides (the game folder's `cache\` written, the game folder
  read); what the op may do there (a write, a create, a truncate or delete-on-close only in a written root or a file
  written in place; a make, a remove or a rename only in a written root, never of the root itself; a rename's target in
  a written root too).
- **The access asked**: `GENERIC_*` made the file's own bits; `WRITE_DAC`, `WRITE_OWNER`, `ACCESS_SYSTEM_SECURITY`,
  `MAXIMUM_ALLOWED` and `GENERIC_ALL` refused; `FILE_EXECUTE` dropped; an unknown flag or share bit refused. The handle
  given carries no more than that (a folder's only what listing it takes).
- **No link followed**: the path is reached from its root one folder at a time, each opened relative to the one before
  with `FILE_OPEN_REPARSE_POINT` (`NtCreateFile`), and a junction or a symbolic link among them refused; the leaf is
  opened the same way (a link there is refused, but by a delete or a rename, which take the link itself); a rename is done
  by handle, its target's folder reached the same way. What was opened is checked again: its final path
  (`GetFinalPathNameByHandleW`) under its root's real one. A root itself may be a junction (a game folder moved to another
  drive): its real path is taken when the builder adds it.
- **Limits**: a request of at most 16 KiB, paths of at most 4096 bytes; 4096 requests at once and 2000 a second more for
  the whole game (past it `GAME_BUILDER_E_BUSY`, which the game waits out); a request that breaks the form (`GAME_BUILDER_E_FRAME`)
  ends its connection, which the game makes again (the channel's `reconnect`) at most once a second.

**The builder's pipes**: three message-mode pipe pairs it makes for each run (`pipe_pair`: a name no one knows, one
instance, its owner's DACL alone, remote clients refused, connected by the builder itself and checked to be), their game
ends in the game's handle list alone (`LONGSHOT_BUILDER_PIPES`; `builder_link/slots.rs` `MAIN`, `PADS_SLOT`, `FILES_SLOT`):

- **main**: the greeting alone, which says what the builder serves (the pads when it found SDL3, the files when it has
  a root);
- **pads**: the controllers ([above](#what-the-builder-does-for-the-game)), and only them: only this pipe's first greeting
  takes them;
- **files**: the file requests, and only them.

A pads or files connection that dropped is made again by the channel's `reconnect`: a new pair, its game end
duplicated into the game, at most 64 a slot a run. Everything else the game asks (links, downloads, summaries, mods'
network) is the builder's channel's.

### What keeps an ACL

Three kinds of folder, and nothing of the player's (the renderer's shader store and the NFC tags are roots, as the
rest). Granted by the builder (`SetNamedSecurityInfoW`, which pushes the ACE down to what the folder holds already, while the builder holds the folder open with no delete sharing, so it is neither renamed nor replaced; a reparse point, or a real path not its own before or after, is refused; accepted: the push walks the children Windows finds, so a hard link the container made in a Write folder gets the ACE on the linked file's own descriptor, which Windows' hard-link mitigation bounds to files the container could write already) because Windows itself or a driver opens it as the container:

- the **program folder** (`bin\`: the exe and its DLLs, read): Windows' loader maps them as the container, which no
  builder can stand in for. On a drive with no permissions there is nothing to grant (and nothing keeps a program out);
  where the account may not change `bin\`'s permissions, the game does not start, with that reason on its error output.
  Program Files is readable by every AppContainer already;
- the drivers' shader caches under `%LOCALAPPDATA%` (`NVIDIA\DXCache`, `NVIDIA\GLCache`, `AMD\VkCache`, `AMD\DxCache`,
  `AMD\DxcCache`, `Intel\ShaderCache`, `D3DSCache`), which the drivers open themselves;
- DLSS's runtime (`%LOCALAPPDATA%\Longshot\ngx`, `RX_VK_DLSS_DIR` from the real environment, never longshot_env.txt: DLLs, read).

Nothing at or above your own folders is ever granted (the profile, `%APPDATA%`, `%LOCALAPPDATA%`, Windows, Program Files,
ProgramData, a drive's root), and nothing on a network share. These checks are made by what a path is on the disk, not only its text: a short (8.3) name is refused, an ACL whose path holds a junction or a symbolic link (or whose real path, `GetFinalPathNameByHandleW`, is another) is dropped, and any grant whose real path is at or above one of those folders' real paths is dropped. A grant added is written to
`%LOCALAPPDATA%\Longshot\sandbox\sandbox_grants.txt`, one record for the PC; no grant reaches that folder or one above it,
so the container can neither change the record nor remove it. A grant an older start made on the player's folders (the
game folder, the user folder, a profile's: before the builder served them) is taken back at the next start and dropped
from the record (`sandbox: N grants of an older start taken back`). `longshot-builder sandbox-revoke` takes back every
grant the record lists and deletes the container's profile: the launcher runs it at uninstall, or when the player turns
the sandbox off. It takes back only the container's own ACEs (its SID comes from its name, `Longshot.Game`, never from
the record) and never touches a path at or above the folders above.

`TMP` and `TEMP` are the user folder's `temp\` for the confined game (your own `%TEMP%` is not granted).

**Your `.nup`** is opened by the builder, read-only, and the confined game reads its files through that handle
(inherited, its value in `LONGSHOT_NUP_HANDLE`; [the game files' index](../../../host/romfs_index.c) takes it once and
checks the `.nup`'s size and TOC as for one it opened itself); the builder serves it too, read alone. A `.nup` the game
cannot read stops with `nup_denied` (there, but not readable), apart from `nup_moved` (not there, or not the one the game
was built from).

**Its standard handles** are never the caller's: a shell's redirection (PowerShell's, a subshell's `> file 2>&1`) or a
console made objects a process started into an AppContainer could be refused as it started, and Windows ended it with
`0xc0000142` before `main()`. The builder gives the game `NUL` as its input and a pipe of its own for each of its output
and error, which a thread copies to the builder's own (a console, a file, a launcher's pipe: the game's output reaches
whoever reads the builder's, in order per stream).

**A drive with no permissions** (FAT32, exFAT: a USB stick, an SD card) needs nothing from the builder: no permissions
there keep the container out, and its opens succeed at once. The game starts confined, but files on that drive are **not
protected from mods** (nothing there can keep a program out), and the log and the Mods tab's first line say so plainly:
`sandbox: WARNING: files on E: are not protected from mods ...`; a player's script mods run, with that warning. The
confined game first checks it can read what it needs (its `hello`'s `start.needs`: the game folder, the user folder, a
RomFS folder or an image from elsewhere, the `.nup` when no handle carries it), through its file layer; when one is
refused it ends at once (exit 72, the path on its error output), and the start with it: it is never started again
unconfined (move the game to an NTFS drive, or `HOS_SANDBOX=0`).

**The Mods tab says when the sandbox is off or partial**, on its first line, in the log's words
(`hos_sandbox_note`, `game_set_sandbox_note`, the tab's `sandbox`): turned off (`HOS_SANDBOX=0`), not confined and why
(its script mods held), or files on a drive with no permissions left unprotected. Nothing when the game is confined whole.

**A headset is not given on Windows yet.** The OpenXR loader (`openxr_loader.dll`, shipped beside the game) and a runtime
installed in Program Files are readable, and the active runtime is named under `HKLM`. But a runtime in a Steam library
is not granted, and the runtimes' services (SteamVR's, Meta's, Virtual Desktop's) are reached through their own named
objects (pipes, shared memory, events; not read in their sources here), which an AppContainer with no capability cannot
open unless the runtime lets `ALL APPLICATION PACKAGES` in. Not run; until it is, a headset on Windows needs
`HOS_SANDBOX=0`.

Windows has no session bus: the game's own SDL keeps the display on there (`SetThreadExecutionState`, in-process).

**When it cannot confine**, the game does not start, and its error output says why (it never starts unconfined but by
`HOS_SANDBOX=0`, the player's own choice): a Windows without AppContainers (before 8), a program folder (`bin\`) whose
permissions your account may not change, a game folder on a network share (the container cannot load a program from
one), a profile's saves on a share, a game folder the builder cannot open, a drive
with no permissions whose files the confined game then cannot read (above).

**When Windows cannot load the confined game** (it ends with `0xc0000142`, `0xc0000135`, `0xc0000139`, `0xc0000022`,
`0xc000007b` or `0xc0000428` within its first 10 seconds), nothing of the game has run: a DLL it starts with did not
load, often one another program puts into every process. The game is **not** started unconfined. The builder (`run`)
starts it once more, plan and all, still confined, with Windows' **legacy extension points** off (`AppInit_DLLs`, window
hooks, Winsock providers, old input methods), and writes `logs\longshot_sandbox.txt` in the game folder: the status of
the first start and what the second did. When the second does not load either, the start ends with the loader's status.

### What needs checking on Windows

Expected to work in an AppContainer, from how Windows treats them (and how UWP apps run): windows, the keyboard and the
mouse (raw input too), D3D11 and D3D12 devices, WASAPI sound output, the clipboard, and reading the drivers in
`System32` and the DriverStore. Known **not** to work without a capability, and so not here: the microphone (WASAPI
capture needs the `microphone` capability: a mod's or the game's voice input gets silence), the network (by design),
other processes' named objects. To be checked by a run, each with the log's `sandbox:` lines:

| What | Why it may fail | What to look at |
|---|---|---|
| **A confined game Windows cannot load** (`0xc0000142`, reported on Windows 11 with an RTX 3060; a player's report on Windows 11 saw it only when started from a subshell with its output redirected) | thought to be the caller's standard handles or console, which the game no longer inherits (the builder gives it its own pipes); not yet confirmed on Windows | the game starts from a redirecting subshell; else `logs\longshot_sandbox.txt`: whether it loaded with extension points off |
| **The plan** | the builder finds what the game's start would (the user folder, the file of switches, the settings file, the saves); a rule of the game's start it does not follow would grant the wrong folder | the log's `sandbox: allowed ...` lines against a `HOS_SANDBOX=0` run's folders; `sandbox: the plan took N ms` |
| **The builder's file service** | every file of the player's folders is opened through it; a caller that opens a file another way (a DLL loaded before the layer, an `NtCreateFile` of its own, Rust's `remove_dir_all`) is refused | the log's `sandbox: allowed ... served by the builder` lines; saves, settings, the pipeline cache, screenshots, bug reports and mods work; a second start compiles nothing; `HOS_SANDBOX=0` to compare |
| **A game folder on NTFS your account may not change, but may read** | `bin\`'s grant is refused: the game does not start, with the reason | the log's `could not be granted ... program folder` |
| **A junction in a written folder that points out of it** | refused by the walk (Wine has no junctions: `tests/test_builder_files_wine.py` cannot make one) | `mklink /J game\cache\esc C:\Windows`; the game's open of `cache\esc\...` is refused |
| **A FAT32 or exFAT drive** | whether an AppContainer may read a drive with no ACLs at all | the log's `WARNING: files on ... are not protected` and a confined run; else `cannot read` on the error output and no start |
| **Vulkan**, per vendor (NVIDIA, AMD, Intel) | the loader finds the ICDs through the registry and the DriverStore; a driver may open a device or a registry key a container is not given. A layer registered under `HKCU` (OBS, RTSS) is not read in a container | the renderer starts; `vk:` lines name the device; the frame rate is the unconfined run's |
| **The drivers' shader caches** | a driver may put its cache under the container's own `%LOCALAPPDATA%\Packages\longshot.game\AC` instead of the folders granted | a second start compiles nothing (`vk:` cache lines); the cache folders' times |
| **Pads through the builder's SDL3** (XInput, DualSense, Switch Pro, 8BitDo) | SDL3 must be beside the builder or the game; one 8BitDo Ultimate 2 over Bluetooth was tried with the C broker before this moved into the builder | each pad opens and its buttons and sticks work; motion, ordinary rumble, hotplug and reconnect; `pads:` lines in the builder's log |
| **Switch 2 Pro over USB** | Longshot's USB driver creates a virtual pad in the game process, which the builder cannot see. It is disabled in the sandbox, including its NFC reader | use `HOS_SANDBOX=0` for this USB driver |
| **WASAPI output** | should work | sound plays, the output device can be changed |
| **The Steam overlay, Steam Input**, other injected overlays (Discord's, RTSS, the NVIDIA overlay) | they are injected into the process Steam started (the builder), may not follow into the game, and talk to their host through named objects a container cannot see | the overlay opens; Steam Input's layout applies to the builder's pads |
| **A crash's minidump** (`HOS_CRASH_MINIDUMP`) | the builder writes it from outside; the game's exception address is the game's | `bug-reports\local-only\<record>.dmp` and its `.outcome.txt` after `HOS_CRASH_TEST` |
| **A restart from the Insert menu** | the builder starts the game again (the channel's `restart`): the game starts no process (`PROCESS_CREATION_CHILD_PROCESS_RESTRICTED`), and a builder that does not take it leaves the game only exiting | the restart comes back, still confined (`sandbox: in the AppContainer`) |
| **The control bridge** (`HOS_CONTROL`, development only) | the builder serves it ([control-bridge](control-bridge.md)) | `dev.py` tools that use it |

The Test Farm's sandbox check (#544's AppContainer) is where these are settled: one run on each GPU vendor with a script
mod on, a window, sound and pads, and the same run with `HOS_SANDBOX=0` to compare. Until it has, every Windows run is
confined by default all the same: a step that fails ends the start with its error line, but a step that succeeds
and leaves something broken (a pad, a driver's cache) is what `HOS_SANDBOX=0` is for.

## For contributors

- `host/sandbox_plan.h`: Linux's decisions, plain C (whether, the ABI plan, the rules, the seccomp filter).
  `builder/crates/build-core/src/sandbox_linux.rs`: the confinement, from ABI 1 (the rules ported from
  `host/sandbox_plan.h`, the folders found and made, Landlock applied in the child before its exec, the pads' pair made);
  its unit tests mirror the plan's. A rule changed in one changes in the other.
  `builder/crates/build-core/src/private_folders.rs`: the private folders below ABI 9 (planned in the builder, tried in
  a throwaway child, made in the game's child before Landlock).
- `host/sandbox_linux.c`: the game's part alone on Linux: the builder's word checked with the kernel, the session bus's
  address unset behind the private folders, the seccomp filter, the held reason and the log lines. It never confines its
  own files: where the builder did not, they stay open and a player's script is held. `tests/test_sandbox_linux.py`
  builds it over a stand-in kernel; `tests/test_sandbox_save_folders.py` holds the user folder's list to what
  `host/nn_fs.c` and `host/input_movie.c` write.
- `host/sandbox_win_plan.h`: the game's side of Windows' decisions, plain C (the start decision, the path form, the
  note, the `.nup`'s handle, the needs list); `host/sandbox_windows.c` the confined game's start;
  `builder/crates/build-core/src/sandbox_windows.rs` and its `plan.rs` (the grants and the roots, unit tests on every
  system) and `gather.rs` (their input), the record, the grants, the start and the pipes (`serve`, `dump`);
  `tests/test_sandbox_windows.py` builds the C on any host and reads the sources.
- The file service: `build_core::files_rules` (the requests, roots and rules, deciding on an ask that names no
  system: an op and what an open wants, read, write, create, new, truncate or delete; each rule tested once in both
  fronts' forms), its fronts `files_rules::windows` (the service's path form, CreateFileW's args read as wants, the check
  after an open) and `files_rules::posix` (an absolute path as bytes, `open`'s flags read as wants; Linux's service is not
  built yet), all unit-tested on every system; the game's side puts its requests with `builder_link/files.rs`, its own
  unit tests;
  `build_core::files_windows` (the opens, the walk, the handles; its tests run under Wine as the test runner) and the
  confined game's file layer `host/hos_file_windows.c`, run together under Wine by `tests/test_builder_files_wine.py`
  (the server is build-core's example `files_serve_wine`, the game's client its example `files_client_wine`; no AppContainer there: the game's side is made to see every
  native open refused).
- The pads: `build_core::pads` (the wire, the session, SDL3 loaded at run time; unit tests with a fake), the game's
  client `builder_link/pads.rs` (its unit tests; `tests/test_builder_pads_route.py` for `host/hos_sdl.c`'s routing), over
  `builder_link/slots.rs` (both systems).
- `host/hos_main.c`: where the sandbox starts (`main()`), where the user folder is chosen before it (`user_dir_early`),
  and where the game side is told (`game_set_confined`).
- `game/crates/longshot-game/src/builder_link.rs` and `builder_link/`: the game's one client of the builder (its channel's
  ops, `game/game.h` `game_builder_*`, and its connections, `slots.rs`); the C calls them directly. The ops are `build_driver::channel`'s and
  `build_driver::game_ops`'s; mods' network is `builder/crates/net-broker` (`build_driver::net`).
- A new folder the game writes: add it to `GAME_SUBDIRS` or `USER_SUBDIRS` (`build_core::files_rules`, one list for both
  systems: a root, made before the start), and to the roots' table above. A folder outside them (a cache every
  game folder shares, as the shader store): a field of `build_core::sandbox_linux::Input` and of the Windows plan's input, found as the code that writes it finds
  it, a root. A file at the top of a folder the game does not write: a `writable_file` (a file written whole, its
  stand-in its own), made first if missing. A folder a library the game loads opens itself: a rule
  (`Input::lib_read`, `lib_write`) or, on Windows, an ACL. A device: its
  class in `DEV_DIRS` (`build_core::sandbox_linux`), never a whole `/dev`. A socket: only a server the game needs, never a bus.
- Something new that needs the network, the desktop or a device: a new op of the builder's, with its own limits, never
  a hole in the sandbox; a device's reader is the builder's (`build_core::pads`, `build_core::deck_imu`), its readings
  on a slot. A local integration (another program's IPC, as Discord's) is a system mod over `longshot/ipc`, the
  builder's net engine's. A call on the session bus: the builder's (`build_core::session_bus`), never the game's.
