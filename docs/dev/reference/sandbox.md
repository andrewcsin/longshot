# The process sandbox

The game confines itself at its start, every run: it can read the game folder, write its own folders and files, and
nothing else of your home folder; it has no network of its own. On Linux it does so in place (Landlock and seccomp); on Windows
it starts itself again inside an AppContainer ([below](#windows)). A mod that finds a bug in the script interpreter, a
hostile file, or a bug in the game's own parsers then wins a process that can touch only Longshot's folders and can
send nothing anywhere but where a mod you installed declares it may (the broker holds each grant to that mod's own
`mod.json`, [below](#the-broker)). Why, and what it is for: the Modding API spec, section 12.2.

**When it is on**: every run of the game, with mods or none, wherever the system allows it (`host/hos_main.c`: Linux's
`main()` confines the process before SDL, the sound or Vulkan start a thread; Windows' relaunches the game in the
AppContainer). Not the builder's `--prepare-shaders` run, which runs no game, nor the builder's `mod ...` commands. A step the system refuses leaves the run unconfined on Linux (a kernel without
Landlock), and the log says which; on Windows the game then does not start, and its error output says which (only
`HOS_SANDBOX=0` runs it unconfined).

The game side does not take the host's word for more than it said: `host/hos_main.c` tells it, once the log is open,
whether files and the network were both confined and, on Linux, the local services too (Landlock ABI 9, kernel 7.1, or
below it [the private folders](#the-private-folders): `host/sandbox.h` `hos_sandbox_lets_scripts`, `game/game.h`
`game_set_confined`), and the loader starts a player's script mod (or content module) only then, or when `HOS_SANDBOX=0`
turned the sandbox off; otherwise it leaves it unstarted and says why in the Mods tab and the log (the log's line, and
`hos_sandbox_held_why`, name what to change). Mods of files alone (textures, content packs, cheats) and the system
mods in the game folder's `system_mods/` load either way.


## Who starts the game, and how long it lives

The builder is Longshot (`Longshot.exe`, `Longshot`): it is the program a player starts, and the only one that
starts the game process (`builds/<build>/longshot-game[.exe]`). Started any other way, the game process says so
and ends before anything of it runs ([build](build.md#only-the-builder-starts-the-game)). The game ends with the
builder: `PR_SET_PDEATHSIG` on Linux, the builder's kill-on-close job on Windows (the game no longer breaks away from
it), and the channel's end closing.

**Who confines it.** On Linux from Landlock ABI 9 (kernel 7.1), the builder: it finds the same folders and files and
makes the same rules as the game would (`builder/crates/build-core/src/sandbox_linux.rs`, a port of
`host/sandbox_plan.h`'s rules), adds them to a ruleset before it forks, and between the fork and the exec only sets
`no_new_privs` and restricts the child to the ruleset. It starts [the broker](#the-broker) itself, outside that, and
hands the game its end (`LONGSHOT_BROKER_FD`) and the folder of the session bus's filter (`LONGSHOT_BUS_DIR`). The game
is told `LONGSHOT_SANDBOX_BY_BUILDER=<ABI>`, checks with the kernel that it is confined (the root folder is refused to
it), and only adds its seccomp filter. Below ABI 9 the game still confines itself as below: [the private
folders](#the-private-folders) need a namespace made before Landlock, which refuses a mount once in place. So does a
start the builder could not confine (the log says why), and `HOS_SANDBOX=0` leaves both off. On Windows the game's
first process still confines it; moving that, and the rest of the broker, into the builder is the next step
(`docs/dev/reference/build.md`, "The game's channel to its builder").

## Turning it on or off

`HOS_SANDBOX`, **in the real environment only**. Neither `longshot_env.txt` nor the file `HOS_ENV_FILE` names can set it:
a run the sandbox confined must not be able to turn the next run's sandbox off by writing a file.

| Value | What the game does |
|---|---|
| unset, `1` (or `on`, `true`, `yes`) | Confines itself as far as the system allows, every run, and starts anyway when it cannot (the log says what was not confined). A player's script mods start only when both files and the network were confined (Linux: Landlock and seccomp, and the local services out of reach: Landlock ABI 9, or below it the private folders; Windows: an AppContainer with no capability): a kernel with no Landlock, one older than 7.1 that refuses user namespaces, or a container that refuses seccomp, holds them, and the log says which part failed and what lets them. |
| `0` (or `off`, `false`, `no`) | Never confines itself, and a player's script mods run with everything your user can do. For debugging: a tool that must reach the game's process, a `LONGSHOT_TRACY` build's profiler (which also leaves the network open on its own). |
| `strict` | Confines every run, and refuses to start unless both files and the network could be confined. |

The log says, near its top, what was done: one `sandbox: allowed ...` line per rule with its rights (`r` read, `l` list,
`w` write, `x` run, `c` create, `i` device ioctls, `s` reach a socket, `S` make one), then what stays open on this kernel,
then `sandbox: confined` or what was not.

A mod's author runs it under the rules players run it under: the sandbox is the default. Nor can `longshot_env.txt` set
the broker's own variables (`LONGSHOT_BROKER_FD`, `LONGSHOT_BROKER_PIPE`, `LONGSHOT_SANDBOX_NOTE`, `LONGSHOT_SANDBOX_USER`,
`LONGSHOT_SANDBOX_PROBE`, which the game sets for a restart and the confined game; `HOS_ENV_FILE`'s file cannot either) or the
control bridge's (`HOS_CONTROL*`).

**When something stops working only with the sandbox on**, run once with `HOS_SANDBOX=0`: if that fixes it, the game needs
a folder, a file or a device the rules do not give. Report it with both logs.

## What is confined

**Files** (Landlock). Everything not listed is denied, for reading as well as writing.

| Read (and run) | Written |
|---|---|
| the game folder (never written: not `longshot_env.txt`, not `bin/`, not `image.bin` or the game files' index `longshot_romfs.idx`, not `longshot_version.txt`, not `system_mods/` or `mods/`) | the game folder's `cache/` (the pipeline caches, the button prompts), `logs/`, `bug-reports/`, `modcache/`, `perf_pending/`, `perf_sent/`, `user/`; in an organized game folder (#2708: its image in `data/`) the logs, crash records and summaries are `diagnostics/logs/`, `diagnostics/bug-reports/`, `diagnostics/perf_pending/` and `diagnostics/perf_sent/` instead (`host/sandbox_plan.h` `sbx_game_subdir`), the rest where they are |
| your `.nup`, wherever it is, read alone: the game reads its files in place from it ([the game files' index](../../../host/romfs_index.h); its path is taken from the index's header before the game opens it) | the renderer's shader store, which every game folder shares (`~/.cache/longshot/shaders`, or `LONGSHOT_SHADER_STORE` when it names a narrow folder) |
| the system: `/usr`, `/lib*`, `/bin`, `/opt`, `/etc` (read only), `/nix/store`, Flatpak's `/app`, Steam's runtime (`/run/host`, `/run/pressure-vessel`) | in the user folder (`--user`, else `~/.local/share/longshot`, the place an older build's `user/` is moved to before the sandbox starts): `save/`, `save-work/` (the saves' work copies, their locks and journals), `temp/`, `cache/`, `nfc/`, `recordings/` (input recordings), `modstore/` (the script mods' data and settings). The user folder itself is only listed: the launcher keeps its own `launcher/` there (settings, builds, toolchains), which the game neither reads nor writes. With a launcher profile (`LONGSHOT_PROFILE`), its `saves/` folder's `save/`, `save-work/` and `modstore/` (the mods' per-save data) the same, the folder itself listed |
| `/sys`, `/run/udev`; `/proc` (written only where the kernel lets your user, such as a thread's name; other processes' memory and environment are refused) | the settings' own folder, `settings/` (a launcher profile's, or the game folder's without one), where the settings file is written beside itself and moved over, never in place; single files, written in place: the list of mods (a launcher profile's `profile.json`; none without a profile), the mods' items journal `longshot_mod_items.txt` in the user folder, `mouse_sens.txt` there, the game folder's `language.txt` (`config/language.txt` in an organized folder). Each is made at the start when missing (`profile.json` an empty list), so the Game language row, the Mods tab's switches and the mods' grants are kept: the folder takes no new file, so the game writes them in place where it cannot write a new one beside them (`host/hos_atomic_file.h`) |
| the Vulkan drivers and layers the system, `~/.local/share/vulkan`, `~/.config/vulkan` and the `VK_*` variables name, and the folders their libraries are in (the Steam overlay's, MangoHud's); MangoHud's and vkBasalt's settings | the shader caches: Mesa's and NVIDIA's of the game's own (`~/.cache/longshot/mesa`, `~/.cache/longshot/nvidia`, which the game names in `MESA_SHADER_CACHE_DIR` and `__GL_SHADER_DISK_CACHE_PATH` when neither you nor Steam named one; else the one named), AMDVLK's (`~/.cache/AMD/VkCache`); Steam's `STEAM_FOSSILIZE_DUMP_PATH` |
| `LD_LIBRARY_PATH`, `LD_PRELOAD` and its folders; Steam's `linux64`, `ubuntu12_*` and runtime, when Steam started the game | a private `/tmp/longshot-<uid>`, which the game gets as `TMPDIR`; `/dev/shm` when Steam started the game (its overlay) |
| X11's cookie, PulseAudio's cookie, PipeWire's and ALSA's settings, `~/.drirc` | `LONGSHOT_NFC_DIR`, `HOS_CONTROL`'s folder; `~/.local/share/longshot/nfc` |
| `--romfs`, the image, `HOS_ENV_FILE`; the profile's `mods/` (its manual mods) and each `LONGSHOT_DEV_MODS` folder (the development mods); `RX_VK_DLSS_DIR` when it holds DLSS's runtime; `~/.local/share/longshot/ngx`; the profile's `trust.json`, read alone (made first when missing: the unsafe tier's grants and the code the player accepted, which the launcher or an unconfined game writes and the broker only narrows, [below](#the-trust-file)) | the folders of diagnostic switches set in the real environment (`RX_VK_SHOTS`, `HOS_PROFILE_DIR`, `RX_VK_FRAME_LOG`'s, the dumps'), never the home, the root or a system folder |

A launcher profile (`LONGSHOT_PROFILE=<p>`, [profiles](profiles.md)) needs no rule of its own: the game sets the
profile's switches before the sandbox looks, so `<p>/mods/` is read, `<p>/saves/` is the saves' folder (host/save_dir.h: its
`save/`, `save-work/` and `modstore/` written, itself listed), `<p>/settings/` holds the settings file (the folder written, its file replaced
whole), `<p>/profile.json` is the list (written in place), and `<p>/trust.json` is the trust file (read; the broker
narrows it). Nothing else of `<p>` is granted, on Linux and on Windows (`tests/test_sandbox_profile.py`). Without a
profile the settings' folder is the game folder's `settings/`, and there is no list, no trust file and no mods folder to grant. The source mods' store (the builder cache's
`mods/`) has no switch naming it yet, so it has no read grant: a confined game could not read a source mod there.

**Devices**, by class, with their ioctls: the GPU (`/dev/dri`, NVIDIA's nodes, `/dev/dma_heap`, `/dev/udmabuf`),
controllers (`/dev/input`; the `/dev/hidraw*` there at the start), sound (`/dev/snd`) and USB (`/dev/bus/usb`).
`/dev/null`, `/dev/zero` and the random devices are written with no ioctl. Never a terminal (`TIOCSTI` types into it) and
never `/dev/uinput` (a keyboard of the game's own). A hidraw controller plugged in after the start is reached through
`/dev/input` instead.

**Sockets** (Landlock ABI 9; below it, the same list through [the private folders](#the-private-folders)): the Wayland,
X11, PipeWire and PulseAudio sockets (also where `PULSE_SERVER` or `PIPEWIRE_REMOTE` names one, as in Steam's runtime),
the system log, nvidia-persistenced, and the broker's filter of the session bus ([below](#the-session-bus)). Not the
session bus itself or the system bus, not another program's (a mod's local IPC is the broker's), not ssh-agent's or
gpg-agent's, not anything else in `$XDG_RUNTIME_DIR`. With the Headset row on, also the OpenXR runtime's one socket
([below](#a-headset)).

**The network** (seccomp, on every kernel): a socket can be made for local connections (`AF_UNIX`) and udev's events
(`AF_NETLINK`), nothing else: no IPv4, no IPv6, no raw packets, and no `io_uring` (whose sockets would get past the
filter). From ABI 4 Landlock also refuses TCP through a socket the game was handed already open.

The filter is installed with `SECCOMP_FILTER_FLAG_SPEC_ALLOW`: a kernel before 5.16 would otherwise turn on the Spectre
v4 mitigation (SSBD) for every filtered thread, a cost on every game thread with nothing to protect here. A kernel before
4.17, which knows no such flag, gets the filter without it.

**The kernel's riskier corners** (the same filter, applied after the private folders' namespace is made): no namespaces
(`clone` and `unshare` with a namespace flag, `setns`;
`clone3`, whose flags the filter cannot read, answers "not there", and the C library falls back to `clone`). A user
namespace would make the game root of a network of its own, and so reach netlink's nf_tables and the rest of the kernel's
root-only code. Nor `userfaultfd`, the keyrings (`keyctl`, `add_key`, `request_key`), `perf_event_open`, `bpf` or `ptrace`,
which the game does not use (`HOS_WATCH`'s data breakpoints are `perf_event_open`'s: they need `HOS_SANDBOX=0`). `ptrace`
is Landlock's to scope too; the filter refuses it where Landlock is missing as well. `process_vm_readv` stays (the crash
recorder reads the game's own memory with it), as do `personality` and `socketpair`, which reach nothing new.

## What stays open

Landlock grew with the kernel. On an older one the game is still confined, with these left open (the log lists the ones
that apply):

| Landlock ABI (kernel) | What it adds | Before it |
|---|---|---|
| none | | files and folders are not confined: the game can read and write what your user can. The network is still closed. |
| 1 (5.13) | files and folders | |
| 2 (5.19) | renames between folders | such a rename is refused (an older build's saves are moved before the sandbox starts, so they are not) |
| 3 (6.2) | truncation | truncating a file opened for writing is not checked |
| 4 (6.7) | TCP | TCP through a socket handed in already open |
| 5 (6.10) | device ioctls | ioctls on the devices above go unchecked |
| 6 (6.12) | signals scoped | signals to your other processes |
| 8 (7.0) | every thread at once | (the game confines itself before its first thread, so nothing is missed) |
| 9 (7.1) | pathname sockets, and abstract ones scoped | **the session bus and every local service of yours**: a confined game could ask one that is not confined (a file manager, `systemd --user`) to act for it. Below 9 the game hides them behind [the private folders](#the-private-folders) instead, and a player's script mods run. Only where the system refuses the user namespace those need are they held (the log and the Mods tab say why and what lets it; `HOS_SANDBOX=0` runs them unconfined, the player's own choice); the game itself, its system mods and mods of files alone run either way |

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
game: a socket made later is not reached. With the sandbox on, quit and start the game after turning the row on: a restart
from the Insert menu keeps the rules of the run before.

The row is in the settings file, which the confined game writes: a run taken over can turn it on for the next run. What
is given is still only the active runtime the player installed, and its socket only while its service runs.

Each grant writes its `sandbox: allowed ...` line, ending `(Headset)` (below ABI 9 the socket shows as its
`sandbox: bound back` line instead); what is not given writes a `sandbox: Headset: ...` line (no runtime found, a
manifest, a library or a socket not there, a manifest that is not a file with a `library_path`, a library in a folder too
wide to give). `host/sandbox_linux.c` `openxr_runtime` finds them, `host/sandbox_plan.h` `sbx_openxr_socket` holds the
table above, and `tests/test_sandbox_linux.py` checks both. On Windows nothing is given yet ([below](#windows)).

## The broker

A small process started just before the game is confined (`longshot --broker`: by the builder from Landlock ABI 9,
else by the game), outside the sandbox, without the game's `LD_PRELOAD`, and not dumpable (no other process of yours can read its memory). It holds what the confined game may
not, and nothing more:

- **The session bus's filter**: a few calls of the screensaver's and gamemode's, nothing else ([below](#the-session-bus)).
- **Taking a grant back** (`BROKER_TRUST`) in the profile's `trust.json` ([below](#the-trust-file)).
- **Opening a link or a folder** (the Insert menu's Save my pipeline list: its folder and its issue): https links under
  the issue address the version's stamp names (`crash_issue=`) and Longshot's own pages; folders and `.txt`, `.json` and `.log` files under the game
  folder's `logs/` and `bug-reports/` (an organized folder's `diagnostics/logs/` and `diagnostics/bug-reports/`; links followed first, so one pointing out of them is refused; a file is opened without following a link, checked to be the
  one checked, and copied under a name of the broker's (`open-N.txt`) into a folder of its own, `$XDG_RUNTIME_DIR/longshot-open-*`, which `xdg-open` is
  handed, so a link swapped in after the check is never opened; that folder keeps the last 4 copies and 64 MiB at most, and
  is removed when the broker exits); one a second, checked before anything is copied. A folder is walked again without
  following a link and checked to be the one checked, but the file manager opens it by its path later: a link swapped in
  that window can show the game another folder, never run a program.
  Nothing else: opening an arbitrary file would let `xdg-open` run a program.
- **Mods' network and local IPC** (`longshot/net`, `longshot/ipc`, spec 9.4; the engine is `host/broker_net.c`,
  [broker-net.md](broker-net.md); a build without it answers a net channel's request with `BROKER_E_NONE`). The game asks for a channel of its own, one at a time, and the
  broker runs mods' network engine on it, on a thread of its own: every grant, origin, address rule, pin and limit is
  checked there, as it is in-process, and each grant the game sends is held to what its mod's own manifest (`mod.toml` or `mod.json`) requires (an
  optional permission is never in the bound: its yes is `profile.json`'s, which the game writes). The broker reads those
  manifests itself from the profile's `mods/`, the `LONGSHOT_DEV_MODS` folders and `system_mods/` (the game cannot write them), with the game side's own readers
  (`game/game.h` `game_manifest_net`, `game_folder_manifest`, `game_package_manifest`): a grant the game made up grants nothing.
  The bound is what *some* installed mod declares: a compromised game can claim the id of the installed mod with the
  broadest network permission, and no more. Whatever mod numbers the game sends, the engine keeps at most 256 grants
  and 64 connections (each a thread) together. A local endpoint
  (the Discord status's socket, for system/discord) is opened by the broker only when it is one a mod this build ships
  declares ([ipc.md](../../modding/ipc.md)). libcurl is loaded only when a mod first uses the network. A
  confined game never runs the engine itself: with no broker, a mod's connection is refused as `unavailable`.

It talks over a socket pair the game keeps (and a second one, the side channel, which the game asks for at its first
send, so a send's wait never holds its main channel): framed messages of at most 16 KiB, a file descriptor beside a
message where one is needed (a file to send or save, a channel), and a peer that sends a malformed frame, an empty one
or two descriptors loses its channel (`host/broker_frame.h`). It ends when the game has gone. A restart from the Insert menu hands the same broker to the new run, whether or not the
run before was confined. The new run asks the kernel rather than take the broker's word: when a network socket and a
write of the trust file are both refused, the run before confined it whole and it is not confined a second time; else
it confines itself as any start does (keeping the broker), and what it cannot confine holds a player's script mod.

The mods' channel (`BROKER_NET_CHANNEL`) is the same on Linux and on Windows. Co-op does not exist yet; its sockets will
live here too. The updater is the launcher's, which is not confined.

- **Performance summaries** (the launcher's *Send performance statistics*): `gpu/vk/perf_report.cpp` hands the summary's
  file to the broker (`MkwVkHost.broker_perf_send`), which posts it with the system's curl to the stamp's `perf_reports=`
  address, as the renderer does unconfined: https only, no redirect, a plain file of at most 1 MiB, one at a time, 64 a
  run. The answer's status decides what the renderer keeps, as before.
- **Saving a file in Downloads** (the Insert menu's *Save my pipeline list*): the renderer hands the zip to the broker
  (`MkwVkHost.broker_save_download`), as a memory file beside the request. The broker saves it in the Downloads folder
  your desktop names (`user-dirs.dirs`, else `~/Downloads`, else your home folder), under a name of Longshot's only
  (`longshot-<letters, digits, -, _ and .>.zip`), never over a link (it writes `<name>.new` fresh and renames it), at
  most 64 MiB, one every 2 s and 16 a run, then opens that folder. The renderer then asks it to open the "Submit your
  pipelines" issue (`broker_open`, one of Longshot's pages); the report is copied to the clipboard by the game itself,
  through the window's own server.

Without a broker (an unconfined run) the renderer does both itself, as before. The Windows broker does both too, with the
same limits ([below](#windows)).

## The trust file

The profile's `trust.json` (beside its `profile.json`; the only trust file, and none without a profile) keeps the unsafe tier's grants and the code a player accepted
([unsafe mods](../../modding/unsafe.md)). The confined game can read it and never write it, so a game taken
over cannot grant itself the unsafe tier for a later start. When the loader's write of it fails, it asks the broker
(`game_host.h` `hos_trust_set`, `host/broker.h` `hos_broker_trust_set`), and the broker keeps only what narrows the file: a
grant taken back (`api::loader::trust::record`, through `game/game.h` `game_trust_record`). Code accepted and an unsafe
grant added are refused: a confined game's yes to those lasts its run, and the Mods tab asks again at the next start; the
launcher, or a run with the sandbox off, writes the file itself. The game names the file before it confines itself; the
broker checks the request's form, writes the file in place, shows nothing and says each on its standard error, at most
256 a run.

## The session bus

The confined game does not reach the session bus. It reaches a filter of it instead: a socket the broker owns
(`$XDG_RUNTIME_DIR/longshot-bus-<the broker's pid>/bus`, in a folder only your user can enter), which the game is pointed
at before it confines itself (`DBUS_SESSION_BUS_ADDRESS`). Each connection the game makes there gets one of the broker's
own to the real bus, and the broker passes on only these calls, and only their replies back:

| Call | For | Checked |
|---|---|---|
| `org.freedesktop.DBus.Hello` | every connection's first call | once, first |
| `org.freedesktop.ScreenSaver` `Inhibit` (`ss`), `UnInhibit` (`u`) on `/org/freedesktop/ScreenSaver` | SDL keeping the screen on while you play with a controller | destination, path, interface, signature |
| `org.freedesktop.portal.Inhibit` `Inhibit` (`sua{sv}`) on `/org/freedesktop/portal/desktop`, and `org.freedesktop.portal.Request` `Close` under `/org/freedesktop/portal/desktop/request/` | the same in a Flatpak or a Snap | the same |
| `com.feralinteractive.GameMode` `RegisterGame`, `UnregisterGame` (`i`) on `/com/feralinteractive/GameMode` | gamemode (`gamemoderun`) | the same, and the process id is the game's own (the kernel says who connected) |

Anything else is answered `org.freedesktop.DBus.Error.AccessDenied` by the filter, so the caller does not wait: no
`AddMatch` (no signal is subscribed, so none comes back), no other destination, no name owned, no other method of the
bus's. Of what the bus sends, only the reply to a call let through comes back, once; signals and calls from others are
dropped. No file descriptor passes either way (`NEGOTIATE_UNIX_FD` is refused). The filter authenticates the game as your
user only (`EXTERNAL`, the id the kernel gives), and itself to the bus the same way.

The game's side is untrusted: the filter reads each message whole, every length and offset checked against what came
(at most 64 KiB a message), every name checked against the D-Bus rules, and a message that breaks the format, or a
first call that is not `Hello`, ends that connection. At most 16 calls wait for their replies and 20 go a second per
connection, and four connections at once.

What this keeps: SDL's screensaver inhibit through D-Bus and gamemode work again from inside the sandbox (Wayland's
idle-inhibit and X11's own worked without it). What stays lost: an input method through IBus or Fcitx, the portals'
other calls (the file chooser, settings such as the dark theme), the system tray, and anything else on the bus. Below
Landlock ABI 9 the real bus is out of reach only behind [the private folders](#the-private-folders), which bind the
filter's socket back and not the bus's; where they could not be made, a game that connects to the real bus on purpose
still reaches it (and a player's script mods are held for it). The libraries the game uses find the filter first either
way.

With no session bus (no `DBUS_SESSION_BUS_ADDRESS` naming a UNIX socket, or no `XDG_RUNTIME_DIR`) there is no filter, and
the log says so. With the private folders and no filter, `DBUS_SESSION_BUS_ADDRESS` is unset: the address it named is
hidden.

## The private folders

Below Landlock ABI 9 (kernels before 7.1) Landlock has no right for a pathname socket, so the game would reach every
socket of yours: the session bus (and through it `systemd --user`, which runs any program it is asked to), the system bus,
tmux's and screen's, ssh-agent's, an emacs server's, a container engine's. As Flatpak and bubblewrap do, the builder then
hides them in the game's own child, between the fork and the exec, before Landlock
(`builder/crates/build-core/src/private_folders.rs`; its decisions mirror `host/sandbox_plan.h` `sbx_private_*`):

1. the broker is started outside (with the real folders); the child (one thread, as any child of a fork) makes a user and
   mount namespace (`unshare(CLONE_NEWUSER | CLONE_NEWNS)`), maps your user and group to
   themselves alone (`setgroups` is `deny`), and makes `/` recursively private;
2. it mounts a private tmpfs (`longshot-private` in `/proc/self/mountinfo`) over **`/run`**, **`/tmp`** and
   **`$XDG_RUNTIME_DIR`** when that is under neither, each with its folder's mode;
3. it binds back into them only what the rules name there, the folders on the way made again with their modes and the
   links on the way made again: the Wayland socket (`$WAYLAND_DISPLAY`, `wayland-*`, gamescope's), PipeWire's
   (`pipewire-0`, or `$PIPEWIRE_REMOTE`'s), PulseAudio's folder (`pulse/`, or `$PULSE_SERVER`'s socket), X11's folder
   (`/tmp/.X11-unix`) and its cookie when it is there (`$XAUTHORITY`, as KDE's and GNOME's put it in the runtime
   folder), the broker's filter of the session bus, the game's own `TMPDIR` (`/tmp/longshot-<uid>`), udev's database
   (`/run/udev`), the system log (`/dev/log`'s socket in `/run/systemd/journal`), nvidia-persistenced, Steam's runtime
   (`/run/host`, `/run/pressure-vessel`), NixOS's and Guix's `/run` links, the control bridge's folder, any folder a
   switch names there, and the working folder;
4. Landlock follows in the same child, then the exec: the game is not user 0 in the namespace and has `no_new_privs`, so
   the exec leaves it no capability (a game taken over cannot unmount a tmpfs to see under it); the game's seccomp filter
   then refuses every namespace call for good.

What the rules name is all Landlock lets the game read in those folders anyway (from ABI 1), so the game sees no less of
them than before: only no socket it was not given. The session bus, the system bus and every other socket there are gone
from its view, and `DBUS_SESSION_BUS_ADDRESS` names the broker's filter (or is unset). With ABI 6 or later the abstract
sockets are scoped too ([above](#what-stays-open)). A socket bound back is the server's at the start: a sound server
restarted while the game runs is reached again at the game's next start.

**Whole or not at all.** The builder first does every step in a throwaway child that ends before its exec; one that
fails there leaves nothing behind, the builder's log says why (`unshare` refused, with the system's word on user
namespaces, or the step's error), and the game starts without them (`LONGSHOT_SANDBOX_PRIVATE` hands the reason to the
game's held text). Only when the trial made the whole namespace is the game's own child given the plan. The game takes
the private folders as in place only when `/proc/self/mountinfo` shows their tmpfs on every hidden folder.

**A restart** from the Insert menu keeps the namespace (it comes through `execve`, its capabilities do not): the new run
reads `/proc/self/mountinfo` for the private tmpfs on each folder and does not make it again.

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

Every run (the same rule and the same `HOS_SANDBOX` as Linux), the game starts itself
again inside an **AppContainer** named
`Longshot.Game`, with **no capabilities**: no `internetClient`, no private network, no device class of its own, so it has
no network at all. The first process stays outside as the **broker** and ends with the game's exit code once the game and
any restart of it have all ended (after a restart from the Insert menu, the first run's exit code). A launcher that ends that first process ends the confined game too
(a job object).

**Files: through the broker, no permission changed on your folders.** The confined game holds no ACL of its own on the
player's folders. It opens a file as any program does; when Windows refuses the container (`ERROR_ACCESS_DENIED`), the
game's one file layer (`host/hos_file_windows.c`) asks the broker (`BROKER_FILE`), which opens the file as the player,
checks it, and duplicates the handle into the game. Reads and writes on that handle are the game's own, at full speed:
only the open goes through the broker, once per file. So the game folder, the user folder and a profile's may be on
any drive the player can use: NTFS whose permissions the account may not change, FAT32 and exFAT, a USB stick.

The layer is Windows' file functions in the import tables of the game's modules (`CreateFileW`/`A`, `CreateFile2`,
`CreateDirectory*`, `RemoveDirectory*`, `DeleteFile*`, `MoveFile*`, `GetFileAttributes*`, `FindFirstFile*`/`FindNextFile*`/
`FindClose`; the exe, the renderer's DLL, the CRT's `ucrtbase.dll`, and each module loaded later, through `LoadLibrary*`):
the host's C, the renderer's C++ (`fopen`, libc++'s streams), the game side's Rust `std::fs` and every later caller go
through it with no list of call sites to keep. It is installed inside the container once the broker is reached, before
the log or anything else opens a file.

What the broker serves (`host/broker_files.h`, the plan's brokered roots, `host/sandbox_win_plan.h`):

| Read (and listed) | Written (made, removed, renamed in) |
|---|---|
| the game folder and what is in it (`system_mods\`, `mods\`, `image.bin`, `longshot_romfs.idx`, `romfs\`); never written | the game folder's `cache\`, `logs\`, `bug-reports\`, `modcache\`, `perf_pending\`, `perf_sent\`, `user\`; in an organized folder (`data\image.bin`) its diagnostics in `diagnostics\logs\`, `diagnostics\bug-reports\`, `diagnostics\perf_pending\`, `diagnostics\perf_sent\` (`sbxw_game_subdir`) |
| your `.nup`, read alone (also inherited as a handle, below); a `--romfs`, an image elsewhere; the profile's `mods\` and up to 4 `LONGSHOT_DEV_MODS` folders; the mod store's `blobs\` and `versions\`; the profile's `trust.json`, read alone | the user folder's (`--user`, else `%APPDATA%\Longshot`) `save\`, `save-work\`, `temp\`, `cache\`, `nfc\`, `recordings\`, `logs\`, `modcache\`, `modstore\`; the user folder itself only listed (the launcher keeps its `launcher\` there); a launcher profile's `saves\` `save\`, `save-work\`, `modstore\` |
| | the settings' own folder (`settings\`); written in place, never removed or renamed: the profile's `profile.json`, the mods' items journal, the game folder's `language.txt` (`config\language.txt` organized) |

How a request is checked, against a confined game that may have been taken over (`host/broker_files_windows.c`):

- **As text first**: a drive's or a share's whole path only, no `.` or `..`, no alternate data stream (`:` past the
  drive's), no name ending in `.` or a space, no DOS device's name in any part (`CON`, `nul.txt`, `COM1`...), no `\\.\`
  path; the longest root that holds it decides (the game folder's `cache\` written, the game folder read); what the op may
  do there (a write, a create, a truncate or delete-on-close only in a written root or a file written in place; a make,
  a remove or a rename only in a written root, never of the root itself; a rename's target in a written root too).
- **The access asked**: `GENERIC_*` made the file's own bits; `WRITE_DAC`, `WRITE_OWNER`, `ACCESS_SYSTEM_SECURITY`,
  `MAXIMUM_ALLOWED` and `GENERIC_ALL` refused; `FILE_EXECUTE` dropped; an unknown flag or share bit refused. The handle
  given carries no more than that (a folder's only what listing it takes).
- **No link followed**: the path is reached from its root one folder at a time, each opened relative to the one before
  with `FILE_OPEN_REPARSE_POINT` (`NtCreateFile`), and a junction or a symbolic link among them refused; the leaf is
  opened the same way (a link there is refused, but by a delete or a rename, which take the link itself); a rename is done
  by handle, its target's folder reached the same way. What was opened is checked again: its final path
  (`GetFinalPathNameByHandleW`) under its root's real one. A root itself may be a junction (a game folder moved to another
  drive): its real path is taken when the broker starts.
- **Limits**: a request of at most 16 KiB, paths of at most 4096 bytes; 4096 requests at once and 2000 a second more per
  connection (past it `BROKER_E_BUSY`, which the game waits out); a request that breaks the form (`BROKER_E_FRAME`) ends
  its connection.

**What keeps an ACL**, granted by the first process (`SetNamedSecurityInfoW`) as before, because Windows itself opens it
as the container or the game opens it too often to ask:

- the **program folder** (`bin\`: the exe and its DLLs, read): Windows' loader maps them as the container, which no
  broker can stand in for. On a drive with no permissions there is nothing to grant (and nothing keeps a program out);
  where the account may not change `bin\`'s permissions, the game does not start, with that reason on its error output. Program Files is readable by every AppContainer already;
- the drivers' shader caches under `%LOCALAPPDATA%` (`NVIDIA\DXCache`, `NVIDIA\GLCache`, `AMD\VkCache`, `AMD\DxCache`,
  `AMD\DxcCache`, `Intel\ShaderCache`, `D3DSCache`), which the drivers open themselves; the renderer's shader store
  (`%LOCALAPPDATA%\Longshot\shaders`, or `LONGSHOT_SHADER_STORE`) and the NFC tags' folder, opened often: your own
  `%LOCALAPPDATA%`, never the game's or your documents;
- DLSS's runtime (`%LOCALAPPDATA%\Longshot\ngx`, `RX_VK_DLSS_DIR`: DLLs, read); `HOS_ENV_FILE` and
  `SDL_GAMECONTROLLERCONFIG_FILE`, read (SDL opens the latter itself; a refused grant is only said).

Nothing at or above your own folders is ever granted (the profile, `%APPDATA%`, `%LOCALAPPDATA%`, Windows, Program Files,
ProgramData, a drive's root), and nothing on a network share. A grant added is written to
`%LOCALAPPDATA%\Longshot\sandbox\sandbox_grants.txt`, one record for the PC; no grant reaches that folder or one above it,
so the container can neither change the record nor remove it. A grant an older start made on the player's folders (the
game folder, the user folder, a profile's: before the broker served them) is taken back at the next start and dropped
from the record (`sandbox: N grants of an older start taken back`). `longshot-game.exe --sandbox-revoke` takes back every grant
the record lists and deletes the container's profile: the launcher runs it at uninstall, or when the player turns the
sandbox off. It takes back only the container's own ACEs (its SID comes from its name, `Longshot.Game`, never from the
record) and never touches a path at or above the folders above.

`TMP` and `TEMP` are the user folder's `temp\` for the confined game (your own `%TEMP%` is not granted).

**Your `.nup`** is opened by the first process, read-only, and the confined game reads its files through that handle
(inherited, its value in `LONGSHOT_NUP_HANDLE`; [the game files' index](../../../host/romfs_index.c) takes it once and
checks the `.nup`'s size and TOC as for one it opened itself); the broker serves it too, read alone. A `.nup` the game
cannot read stops with `nup_denied` (there, but not readable), apart from `nup_moved` (not there, or not the one the game
was built from).

**Its standard handles** are never the caller's: a shell's redirection (PowerShell's, a subshell's `> file 2>&1`) or a
console made objects a process started into an AppContainer could be refused as it started, and Windows ended it with
`0xc0000142` before `main()`. The first process gives the game `NUL` as its input and a pipe of its own for each of its
output and error, which a thread copies to the first process's own (a console, a file, a launcher's pipe: the game's
output reaches whoever reads the first process's, in order per stream). A caller with no console gives the game none
(`DETACHED_PROCESS`), rather than a new one Windows would make for it inside the container.

**A drive with no permissions** (FAT32, exFAT: a USB stick, an SD card) needs nothing from the broker: no permissions
there keep the container out, and its opens succeed at once. The game starts confined, but files on that drive are **not
protected from mods** (nothing there can keep a program out), and the log and the Mods tab's first line say so plainly:
`sandbox: WARNING: files on E: are not protected from mods ...`; a player's script mods run, with that warning. The
confined game first checks it can read what it needs (`LONGSHOT_SANDBOX_NEEDS`: the game folder, the user folder, a
RomFS folder or an image from elsewhere, the `.nup` when no handle carries it), through its file layer; when one is
refused it ends at once (exit 72, the path on its error output), and the start with it: it is never started again
unconfined (move the game to an NTFS drive, or `HOS_SANDBOX=0`).

**The Mods tab says when the sandbox is off or partial**, on its first line, in the log's words
(`hos_sandbox_note`, `game_set_sandbox_note`, the tab's `sandbox`): turned off (`HOS_SANDBOX=0`), not confined and why
(its script mods held), or files on a drive with no permissions left unprotected. Nothing when the game is confined whole.

**The broker** (`host/broker_windows.c`) speaks the same messages as Linux's, over a named pipe whose permissions name
the container alone and that only a process in the game's job and container may use: the player's files (`BROKER_FILE`, above), opening links and the log folders, taking a grant back in the profile's `trust.json`, mods' network and local IPC (the engine of `host/broker_net.c`, on a channel of
its own: a local endpoint's pipe, which a container cannot open, is opened there), performance summaries and the Downloads folder (each file opened as the game would open it, so the broker reads nothing the game could not):

- **A performance summary** is named by its path, which the broker opens as the game (impersonating it), then posts as
  Linux's broker does: the system's `curl.exe`, the stamp's `perf_reports=` address, https only, no redirect, a plain file
  of at most 1 MiB, one at a time, 64 a run. The game asks on a second connection of its own to the pipe, so a send's
  wait never holds its main channel.
- **A download** (*Save my pipeline list*): the game writes the zip to a file of its own temp folder (the user folder's
  `temp\`), and names it, the file's name and whether to show it in the request (`broker_win_download_put`). The broker
  opens that file as the game, then saves it in the shell's Downloads folder (else your profile folder) under a name of
  Longshot's only, as `<name>.new` made fresh (a link there is removed, never followed) renamed over `<name>`, at most
  64 MiB, one every 2 s and 16 a run, and opens that folder. The game deletes its temp file.

- **Controllers** (`BROKER_PADS`): the confined game's controller poller uses a dedicated authenticated connection.
  The broker grants this channel to the game executable (including its relaunch in the same job).
  The first greeting selects the controller connection. Ordinary connections cannot poll gamepads.
  The broker opens up to eight SDL gamepads and sends their buttons, six axes, motion readings and bounded display
  metadata. Device access stays outside the container; the game keeps its existing mappings, deadzones and input merge.
  Commands can enable or disable the accelerometer/gyroscope and set ordinary motors (16-bit levels,
  durations at most one second). No device path, raw HID report, keyboard or mouse request is accepted. One connection
  owns the controller session; disconnect closes its devices. A failed exchange clears input, with reconnection at
  most once a second. The request timeout allows five seconds for SDL's device initialization/hotplug; these device
  operations can stall the controller poller, as native device opening can. Raw HD haptics are unavailable through this
  transport, so the game selects ordinary motor vibration. Unconfined Windows and Linux retain native SDL access.

**A headset is not given on Windows yet.** The OpenXR loader (`openxr_loader.dll`, shipped beside the game) and a runtime
installed in Program Files are readable, and the active runtime is named under `HKLM`. But a runtime in a Steam library
is not granted, and the runtimes' services (SteamVR's, Meta's, Virtual Desktop's) are reached through their own named
objects (pipes, shared memory, events; not read in their sources here), which an AppContainer with no capability cannot
open unless the runtime lets `ALL APPLICATION PACKAGES` in. Not run; until it is, a headset on Windows needs
`HOS_SANDBOX=0`.

What Linux has and Windows does not need: the session bus's filter. `hos_broker_dbus_proxy` answers
`HOS_BROKER_NOT_ON_WINDOWS` there (a session bus is D-Bus, Linux's), never "no broker".

**When it cannot confine**, the game does not start, and its error output says why (it never starts unconfined but by
`HOS_SANDBOX=0`, the player's own choice): a Windows without
AppContainers (before 8), a program folder (`bin\`) whose permissions your account may not change, a game folder on a
network share (the container cannot load a program from one), a profile's saves on a share, a folder the broker cannot
open, a drive with no permissions whose files the confined game then cannot read (above).

**When Windows cannot load the confined game** (it ends with `0xc0000142`, `0xc0000135`, `0xc0000139`, `0xc0000022`,
`0xc000007b` or `0xc0000428` and never reached the broker), nothing of the game has run: a DLL it starts with did not
load, often one another program puts into every process. The game is **not** started unconfined. The first process
(`host/sandbox_windows.c` `recover`, its decisions `host/sandbox_win_diag.h`):

1. starts it once more as a **probe**, confined as before, watched as its debugger (`host/sandbox_diag_windows.c`); a
   probe ends at `main()`'s first line (`LONGSHOT_SANDBOX_PROBE`). The watching records every module mapped, each DLL's
   initialisation and what it returned (a breakpoint at its entry point and one where that returns to), the exceptions
   and Windows' own loader lines (*loader snaps*, set in the probe's PEB: no registry value, no administrator);
2. when that probe does not load either, probes once with Windows' **legacy extension points** off
   (`AppInit_DLLs`, window hooks, Winsock providers, old input methods);
3. when a probe loaded, starts the game that way, still confined, and says so in the log;
4. else ends with the loader's status.

Either way `logs\longshot_sandbox.txt` in the game folder holds the report: its first line after each probe's heading
names the DLL that failed and whose it is (Windows', the game folder's or another program's), then the exceptions, the
loader's lines and the modules; and whether the game was started as administrator, UAC and the desktop's name. When the
game does not start and no program reads its error output, a message box names the file.

### What needs checking on Windows

The confined gameplay run used one 8BitDo Ultimate 2 over Bluetooth; movement and L-menu input worked. PS4, Switch Pro,
Xbox and other controllers, motion, ordinary rumble, hotplug and reconnect, Steam Input and SDL2 remain to be tested.
Expected to work in an AppContainer, from how Windows treats them (and how UWP apps
run): windows, the keyboard and the mouse (raw input too), D3D11 and D3D12 devices, WASAPI sound output, the clipboard,
and reading the drivers in `System32` and the DriverStore. Known **not** to work without a capability, and so not here:
the microphone (WASAPI capture needs the `microphone` capability: a mod's or the game's voice input gets silence), the
network (by design), other processes' named objects. To be checked by a run, each with the log's `sandbox:` lines:

| What | Why it may fail | What to look at |
|---|---|---|
| **A confined game Windows cannot load** (`0xc0000142`, reported on Windows 11 with an RTX 3060; a player's report on Windows 11 saw it only when started from a subshell with its output redirected) | thought to be the caller's standard handles or console, which the game no longer inherits (its own pipes, relayed); not yet confirmed on Windows | the game starts from a redirecting subshell; else `logs\longshot_sandbox.txt`: the DLL its probes name |
| **The broker's file layer** | every file of the player's folders is opened through it; a caller that opens a file another way (a DLL loaded before the layer, an `NtCreateFile` of its own, Rust's `remove_dir_all`) is refused | the log's `sandbox: allowed ... through the broker` lines; saves, settings, the pipeline cache, screenshots, bug reports and mods work; a second start compiles nothing; `HOS_SANDBOX=0` to compare |
| **A game folder on NTFS your account may not change, but may read** | `bin\`'s grant is refused: the game does not start, with the reason | the log's `could not be granted ... program folder` |
| **A junction in a written folder that points out of it** | refused by the walk (Wine has no junctions: tests/test_broker_files_wine.py cannot make one) | `mklink /J game\cache\esc C:\Windows`; the game's open of `cache\esc\...` is refused |
| **A FAT32 or exFAT drive** | whether an AppContainer may read a drive with no ACLs at all | the log's `WARNING: files on ... are not protected` and a confined run; else `cannot read` on the error output and no start |
| **Vulkan**, per vendor (NVIDIA, AMD, Intel) | the loader finds the ICDs through the registry and the DriverStore; a driver may open a device or a registry key a container is not given. A layer registered under `HKCU` (OBS, RTSS) is not read in a container | the renderer starts; `vk:` lines name the device; the frame rate is the unconfined run's |
| **The drivers' shader caches** | a driver may put its cache under the container's own `%LOCALAPPDATA%\Packages\longshot.game\AC` instead of the folders granted | a second start compiles nothing (`vk:` cache lines); the cache folders' times |
| **XInput pads** | `xinput1_4` talks to the XUSB driver through a device interface | an Xbox pad moves Link |
| **HID pads through SDL** (DualSense, Switch Pro) | opening `\\?\HID#...` needs device access a capability-free container may not have; WGI can enumerate a device without usable input. SDL device access now runs in the controller broker | each pad opens and its buttons and sticks work; test motion, ordinary rumble and reconnect separately. Raw HD haptic reports are not brokered |
| **Switch 2 Pro over USB** | Longshot's USB driver creates a virtual pad in the game process, which the broker cannot see. It is disabled in the sandbox, including its NFC reader | use `HOS_SANDBOX=0` for this USB driver; test the controller and NFC reader outside the sandbox |
| **WASAPI output** | should work | sound plays, the output device can be changed |
| **The Steam overlay, Steam Input**, other injected overlays (Discord's, RTSS, the NVIDIA overlay) | they are injected into the process Steam started (the broker), may not follow into the game, and talk to their host through named objects a container cannot see | the overlay opens; Steam Input's layout applies |
| **A restart from the Insert menu** | the new run waits for the old one by its process id | the restart comes back, still confined (`sandbox: in the AppContainer`) |
| **The control bridge** (`HOS_CONTROL`, development only) | a pipe the confined game makes may not be reachable from outside | `dev.py` tools that use it |

The Test Farm's sandbox check (#544's AppContainer) is where these are settled: one run on each GPU vendor with a script
mod on, a window, sound and pads, and the same run with `HOS_SANDBOX=0` to compare. Until it has, every Windows run is
confined by default all the same: a step that fails ends the start with its error line, but a step that succeeds
and leaves something broken (a pad, a driver's cache) is what `HOS_SANDBOX=0` is for.

## For contributors

- `host/sandbox_plan.h`: the decisions, plain C (whether, the ABI plan, the rules, the seccomp filter).
- `host/sandbox_win_plan.h`: Windows' decisions, plain C (the relaunch, the grants and their record, the pipe's name and
  permissions, the confined game's environment); `host/sandbox_windows.c` applies them; `host/broker_windows.c` is the
  broker there and the client's side; `tests/test_sandbox_windows.py` builds the plan on any host and reads the sources.
  The broker's file service: `host/broker_files.h` (its requests, roots and rules, plain C: `tests/test_broker_files.py`),
  `host/broker_files_windows.c` (the opens, the walk, the handles) and the confined game's file layer
  `host/hos_file_windows.c`, run together under Wine by `tests/test_broker_files_wine.py` (no AppContainer there: a
  second process made to see every native open refused).
  A confined game Windows could not load: `host/sandbox_win_diag.h` (the decisions and the report, plain C) and
  `host/sandbox_diag_windows.c` (the debug loop, run under Wine by `tests/test_sandbox_diag_wine.py`).
- `builder/crates/build-core/src/sandbox_linux.rs`: the confinement, from ABI 1 (the rules ported from
  `host/sandbox_plan.h`, the folders found and made, Landlock applied in the child before its exec, the broker
  started); its unit tests mirror the plan's. A rule changed in one changes in the other.
  `builder/crates/build-core/src/private_folders.rs`: the private folders below ABI 9 (planned in the builder, tried in
  a throwaway child, made in the game's child before Landlock).
- `host/sandbox_linux.c`: the game's part alone: the builder's word checked with the kernel, the broker adopted, the
  session bus through its filter, the seccomp filter, the held reason and the log lines. It never confines its own
  files: where the builder did not, they stay open and a player's script is held. `tests/test_sandbox_linux.py` builds it
  over a stand-in kernel; `tests/test_sandbox_save_folders.py` holds the
  user folder's list to what `host/nn_fs.c` and `host/input_movie.c` write.
- `host/hos_main.c`: where the sandbox starts (`main()`), where the user folder is chosen before it (`user_dir_early`),
  and where the game side is told (`game_set_confined`).
- `host/broker.c`, `host/broker.h`, `host/broker_frame.h`, `host/broker_trust.h`: the broker, its client calls, its
  messages; `tests/test_broker_frame.py`. `host/broker_grants.c`: a network grant's bound from the mods' own manifests.
  What the broker reads of mods it asks the game side's Rust (`game/game.h`: `game_mod_id_valid`, `game_manifest_net`,
  `game_package_manifest`, `game_trust_record`; `game/crates/longshot-game/src/broker.rs`), the executable being one.
- A new folder the game writes: add it to `sbx_game_subdirs` or `sbx_user_subdirs` (it is made before the rules), and on
  Windows to `sbxw_game_subdirs` or `sbxw_user_subdirs`, and to the tables above. A folder outside them (a cache every
  game folder shares, as the shader store): a field of `SbxInput` and `SbxwInput`, found as the code that writes it finds
  it. A file at the top of a folder the game does not write: a `writable_file` in `hos_sandbox_start`, made
  first if missing. A device: its class in `sbx_dev_dirs`, never a whole `/dev`. A socket: only a server the game needs,
  never a bus.
- Something new that needs the network or the desktop: a new broker message type, with its own limits, never a hole in
  the sandbox. A call on the session bus: a row of `DBP_ALLOWED` in `host/dbus_proxy.h` (its destination, path,
  interface, member and signature, all exact), the table above, and its case in `tests/test_dbus_proxy.py`.
- `host/dbus_proxy.h`: the bus filter's reading of the D-Bus format, its list, its authentication, as plain C;
  `host/broker_dbus.c`, its socket and loop; `tests/test_dbus_proxy.py`.
