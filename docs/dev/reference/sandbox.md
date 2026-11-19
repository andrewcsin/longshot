# The process sandbox

On Linux the game confines itself at its start, for every player, modded or not: it can read the game folder, write
its own folders, and nothing else of your home folder; it has no network of its own. A mod that finds a bug in the
script interpreter, a hostile file, or a bug in the game's own parsers then wins a process that can touch only Longshot's
folders and cannot send anything anywhere. Why, and what it is for: the Modding API spec, section 12.2. The rules the code
keeps: [the architecture page](architecture.md#the-process-sandbox).

Windows is not confined yet ([below](#windows)).

## Turning it off

`HOS_SANDBOX` (in the environment or `longshot_env.txt`):

| Value | What the game does |
|---|---|
| unset, `1` | Confines itself as far as the kernel allows, and starts anyway when it cannot (the log says what was not confined). |
| `0` | Runs unconfined. For debugging: a tool that must reach the game's process, a switch that writes a dump outside the game's folders, a `LONGSHOT_TRACY` build's profiler (which also leaves the network open on its own). |
| `strict` | Refuses to start unless both files and the network could be confined. |

The log says, near its top, what was done: one `sandbox: allowed ...` line per folder with its rights (`r` read, `w` write,
`x` run, `c` create, `i` device ioctls, `s` reach a socket, `S` make one), then what stays open on this kernel, then
`sandbox: confined` or what was not.

**When something stops working only with the sandbox on**, run once with `HOS_SANDBOX=0`: if that fixes it, the game needs
a folder or a device the rules do not give. Report it with both logs.

## What is confined

**Files** (Landlock). Everything not listed is denied, for reading as well as writing.

| Read (and run) | Read and write |
|---|---|
| the game folder | the game folder's `cache/`, `logs/`, `bug-reports/`, `modcache/`, `user/` |
| the system: `/usr`, `/lib*`, `/bin`, `/opt`, `/etc` (read only), `/nix/store`, Flatpak's `/app`, Steam's runtime (`/run/host`, `/run/pressure-vessel`) | the user folder (`--user`, else `~/.local/share/longshot`): saves, settings, mods' data |
| `/sys`, `/run/udev`, `/proc` | `~/.local/share/longshot` (saves, NFC tags, DLSS) |
| the Vulkan drivers and layers the system, `~/.local/share/vulkan`, `~/.config/vulkan` and the `VK_*` variables name, and the folders their layers' libraries are in (the Steam overlay's, MangoHud's) | the shader caches: Mesa's (`~/.cache/mesa_shader_cache*`, or `MESA_SHADER_CACHE_DIR`), NVIDIA's (`~/.cache/nvidia`, or `__GL_SHADER_DISK_CACHE_PATH`) |
| `LD_LIBRARY_PATH`, `LD_PRELOAD` | `/dev`: the GPU (`/dev/dri`, `/dev/nvidia*`), `/dev/udmabuf`, controllers (hidraw, evdev) as they are plugged in, with their ioctls; `/dev/shm` (the Steam overlay) |
| X11's cookie, PulseAudio's cookie, PipeWire's and ALSA's settings, `~/.drirc` | `HOS_OPTIONS_FILE`'s folder, `LONGSHOT_NFC_DIR`, `HOS_CONTROL`'s folder |
| `--romfs`, the image, `HOS_ENV_FILE`, `HOS_MODS`, `RX_VK_DLSS_DIR` | |

Started without `--user` (not through the launcher), the settings file is the game folder's own, so the game folder is
writable; the launcher always passes `--user`.

**Sockets** (Landlock ABI 9): the Wayland, X11, PipeWire and PulseAudio sockets only. Not the session bus, not Discord's
(the broker's), not anything else in `$XDG_RUNTIME_DIR`.

**The network** (seccomp, on every kernel): a socket can be made for local connections (`AF_UNIX`) and udev's events
(`AF_NETLINK`), nothing else: no IPv4, no IPv6, no raw packets, and no `io_uring` (whose sockets would get past the
filter). From ABI 4 Landlock also refuses TCP through a socket the game was handed already open.

## What stays open, per kernel

Landlock grew with the kernel. On an older one the game is still confined, with these left open (the log lists the ones
that apply):

| Landlock ABI (kernel) | What it adds | Open below it |
|---|---|---|
| none | | files and folders: the game can read and write what your user can. The network is still closed. |
| 1 (5.13) | files and folders | |
| 2 (5.19) | renames between folders | a rename between two writable folders is refused (moving old saves into `~/.local/share/longshot` fails, and they stay where they were) |
| 3 (6.2) | truncation | truncating a writable file |
| 4 (6.7) | TCP | TCP through a socket handed in already open |
| 5 (6.10) | device ioctls | ioctls on any device the game can open |
| 6 (6.12) | abstract sockets and signals | X11's abstract socket, some D-Bus ones, signals to your other processes |
| 8 (7.0) | every thread at once | (the game confines itself before its first thread, so nothing is missed) |
| 9 (7.1) | pathname sockets | **the session bus and every local service of yours**: a confined game could ask one that is not confined (a file manager, `systemd --user`) to act for it |

SteamOS 3.8 runs 6.16 (ABI 7): everything up to the session bus is closed there. UDP has no Landlock right at all yet,
which is why the seccomp filter is there on every kernel.

## The broker

A small process the game starts just before it confines itself (`longshot --broker`), outside the sandbox. It holds what
the confined game may not, and nothing more:

- **Discord's status.** The game asks it for Discord's local socket; the broker connects and relays the frames, checking
  the game's side: the handshake with the application's id, `SET_ACTIVITY`, and nothing else of Discord's RPC.
- **Sending a crash report** (the crash window's Send, or the launcher's "send automatically"). The broker posts the
  report file to the address in the game folder's `longshot_version.txt`, which it read itself before the game was
  confined, over https, with no redirect followed; at most three a run, 8 MiB each.
- **Opening a link or a folder** (the crash window's Report manually and Open the log folder): https links under the
  crash window's issue address and Longshot's own pages; folders and `.txt`, `.json` and `.log` files under the game
  folder's `logs/` and `bug-reports/`. Nothing else: opening an arbitrary file would let `xdg-open` run a program.
- **Keeping the crash window alive.** The crash window's helper asks it to move itself (and the broker) into a systemd
  scope of their own, so an out-of-memory stop of the game's scope does not end them.

It talks over a socket pair the game keeps (and one more for the crash window's helper): framed messages of at most
16 KiB, a file descriptor beside a message where one is needed (the report, Discord's stream), and a peer that sends a
malformed frame loses its channel (`host/broker_frame.h`). It ends when the game and the crash window have both gone. A
restart from the Insert menu hands the same broker to the new run.

Mods' network access (`net`, spec 9.4) will go through this broker as well. Co-op does not exist yet; its sockets will
live here too. The updater is the launcher's, which is not confined.

**Not yet through the broker:** the Insert menu's *Save my pipeline list* still writes to `~/Downloads` and opens the
folder and the issue with `xdg-open` itself; under the sandbox the file is not written and what opens is confined.

## Windows

Not confined yet: the log says `sandbox: not on Windows yet`. The plan (`host/sandbox_windows.c`): the game relaunches
itself into an AppContainer with no capabilities (so no network), the first process staying outside as the broker; the
launcher grants the container the game folder (read) and the user folder and caches (write) at install. Vulkan, sound,
controllers and overlays inside an AppContainer have not been tried yet; the Test Farm's sandbox check is where they will
be.

## For contributors

- `host/sandbox_plan.h`: the decisions, plain C (the ABI plan, the rules, the seccomp filter); `tests/test_sandbox_linux.py`.
- `host/sandbox_linux.c`: finds the folders, applies the plan, keeps the log lines.
- `host/broker.c`, `host/broker.h`, `host/broker_frame.h`: the broker, its client calls, its messages; `tests/test_broker_frame.py`.
- A new folder the game writes, a device, or a socket it needs: add it to `sbx_rules_build` and to the table above, with
  why. A folder must exist before the rule is made (Landlock names what is there): make it in `hos_sandbox_start` first.
- Something new that needs the network or the desktop: a new broker message type, with its own limits, never a hole in
  the sandbox.
