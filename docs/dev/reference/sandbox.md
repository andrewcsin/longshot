# The process sandbox

On Linux the game can confine itself at its start: it can read the game folder, write its own folders and files, and
nothing else of your home folder; it has no network of its own. A mod that finds a bug in the script interpreter, a
hostile file, or a bug in the game's own parsers then wins a process that can touch only Longshot's folders and cannot
send anything anywhere. Why, and what it is for: the Modding API spec, section 12.2. The rules the code keeps:
[the architecture page](architecture.md#the-process-sandbox).

**When it is on** (decided for now, pending the owner, so that a game with no mods starts nothing new, spec gate 16.5):
only while a **script mod** is on, a mod whose `mod.json` names a `runtime`. A game with no mods, or with mods made of
files alone (textures, ExeFS patches, cheats), runs as before: unconfined, and with no broker process.

Windows is not confined yet ([below](#windows)).

## Turning it on or off

`HOS_SANDBOX`, **in the real environment only**. `longshot_env.txt` cannot set it: a run the sandbox confined must not be
able to turn the next run's sandbox off by writing a file.

| Value | What the game does |
|---|---|
| unset | Confines itself as far as the kernel allows **while a script mod is on**, and starts anyway when it cannot (the log says what was not confined). |
| `1` | The same for every run, with or without mods. |
| `0` | Never confines itself. For debugging: a tool that must reach the game's process, a `LONGSHOT_TRACY` build's profiler (which also leaves the network open on its own). |
| `strict` | Confines every run, and refuses to start unless both files and the network could be confined. |

The log says, near its top, what was done: one `sandbox: allowed ...` line per rule with its rights (`r` read, `l` list,
`w` write, `x` run, `c` create, `i` device ioctls, `s` reach a socket, `S` make one), then what stays open on this kernel,
then `sandbox: confined` or what was not.

**When something stops working only with the sandbox on**, run once with `HOS_SANDBOX=0`: if that fixes it, the game needs
a folder, a file or a device the rules do not give. Report it with both logs.

## What is confined

**Files** (Landlock). Everything not listed is denied, for reading as well as writing.

| Read (and run) | Written |
|---|---|
| the game folder (never written: not `longshot_env.txt`, not the executable, not `longshot_version.txt`) | the game folder's `cache/`, `logs/`, `bug-reports/`, `modcache/`, `perf_pending/`, `perf_sent/`, `user/` |
| the system: `/usr`, `/lib*`, `/bin`, `/opt`, `/etc` (read only), `/nix/store`, Flatpak's `/app`, Steam's runtime (`/run/host`, `/run/pressure-vessel`) | in the user folder (`--user`, else `~/.local/share/longshot`): `save/`, `temp/`, `cache/`, `nfc/`. The user folder itself is only listed: the launcher keeps its own `launcher/` there (settings, builds, toolchains), which the game neither reads nor writes |
| `/sys`, `/run/udev`; `/proc` (written only where the kernel lets your user, such as a thread's name; other processes' memory and environment are refused) | single files, written in place: the settings file, `mods.json`, the game folder's `language.txt` (made at the start when missing, so the Game language row keeps its choice) |
| the Vulkan drivers and layers the system, `~/.local/share/vulkan`, `~/.config/vulkan` and the `VK_*` variables name, and the folders their libraries are in (the Steam overlay's, MangoHud's); MangoHud's and vkBasalt's settings | the shader caches: Mesa's (`~/.cache/mesa_shader_cache*`, or `MESA_SHADER_CACHE_DIR`), AMDVLK's (`~/.cache/AMD/VkCache`), NVIDIA's (`~/.cache/nvidia`, or `__GL_SHADER_DISK_CACHE_PATH`); Steam's `STEAM_FOSSILIZE_DUMP_PATH` |
| `LD_LIBRARY_PATH`, `LD_PRELOAD` and its folders; Steam's `linux64`, `ubuntu12_*` and runtime, when Steam started the game | a private `/tmp/longshot-<uid>`, which the game gets as `TMPDIR`; `/dev/shm` (the Steam overlay) |
| X11's cookie, PulseAudio's cookie, PipeWire's and ALSA's settings, `~/.drirc` | `LONGSHOT_NFC_DIR`, `HOS_CONTROL`'s folder; `~/.local/share/longshot/nfc` |
| `--romfs`, the image, `HOS_ENV_FILE`, `HOS_MODS`; `RX_VK_DLSS_DIR` when it holds DLSS's runtime; `~/.local/share/longshot/ngx` | the folders of diagnostic switches set in the real environment (`RX_VK_SHOTS`, `HOS_PROFILE_DIR`, `RX_VK_FRAME_LOG`'s, the dumps'), never the home, the root or a system folder |

**Devices**, by class, with their ioctls: the GPU (`/dev/dri`, NVIDIA's nodes, `/dev/dma_heap`, `/dev/udmabuf`),
controllers (`/dev/input`; the `/dev/hidraw*` there at the start), sound (`/dev/snd`) and USB (`/dev/bus/usb`).
`/dev/null`, `/dev/zero` and the random devices are written with no ioctl. Never a terminal (`TIOCSTI` types into it) and
never `/dev/uinput` (a keyboard of the game's own). A hidraw controller plugged in after the start is reached through
`/dev/input` instead.

**Sockets** (Landlock ABI 9): the Wayland, X11, PipeWire and PulseAudio sockets (also where `PULSE_SERVER` or
`PIPEWIRE_REMOTE` names one, as in Steam's runtime), the system log, nvidia-persistenced, and the broker's filter of the
session bus ([below](#the-session-bus)). Not the session bus itself or the system bus, not Discord's (the broker's), not
ssh-agent's or gpg-agent's, not anything else in `$XDG_RUNTIME_DIR`.

**The network** (seccomp, on every kernel): a socket can be made for local connections (`AF_UNIX`) and udev's events
(`AF_NETLINK`), nothing else: no IPv4, no IPv6, no raw packets, and no `io_uring` (whose sockets would get past the
filter). From ABI 4 Landlock also refuses TCP through a socket the game was handed already open.

## What stays open

Landlock grew with the kernel. On an older one the game is still confined, with these left open (the log lists the ones
that apply):

| Landlock ABI (kernel) | What it adds | Before it |
|---|---|---|
| none | | files and folders are not confined: the game can read and write what your user can. The network is still closed. |
| 1 (5.13) | files and folders | |
| 2 (5.19) | renames between folders | such a rename is refused: moving old saves into `~/.local/share/longshot` fails, and they stay where they were |
| 3 (6.2) | truncation | truncating a file opened for writing is not checked |
| 4 (6.7) | TCP | TCP through a socket handed in already open |
| 5 (6.10) | device ioctls | ioctls on the devices above go unchecked |
| 6 (6.12) | signals scoped | signals to your other processes |
| 8 (7.0) | every thread at once | (the game confines itself before its first thread, so nothing is missed) |
| 9 (7.1) | pathname sockets, and abstract ones scoped | **the session bus and every local service of yours**: a confined game could ask one that is not confined (a file manager, `systemd --user`) to act for it |

Abstract sockets are scoped from ABI 9 only, though the kernel can from ABI 6: below 9 every pathname socket is open
anyway, and the scope would break obs-vkcapture (which captures through an abstract socket) for little. From ABI 9
obs-vkcapture does not reach OBS from a confined game.

SteamOS 3.8 runs 6.16 (ABI 7): files, devices, signals and TCP are confined there; the session bus is not.

**Open on every kernel**, because the window and the sound need a way into a server that is not confined:

- **X11**, when the game draws through it (not Wayland): XTEST can type and click into your other windows, and another
  window's picture can be read.
- **PulseAudio**: a client can ask the server to load a module, and some modules write files or listen on the network
  (PipeWire's pulse server refuses most).
- **PipeWire**: a client sees your other streams and can record them (the microphone, a screen share).
- The kernel itself, through the GPU's driver and the devices above, and `/proc` (other processes' command lines).

## The broker

A small process the game starts just before it confines itself (`longshot --broker`), outside the sandbox, without the
game's `LD_PRELOAD`, and not dumpable (no other process of yours can read its memory). It holds what the confined game may
not, and nothing more:

- **Discord's status.** The game asks it for Discord's local socket; the broker connects and relays the frames, checking
  the game's side as JSON: the handshake with the application's id (the first id it sees is the only one it takes),
  `SET_ACTIVITY`, and nothing else of Discord's RPC, whatever the spelling of its keys.
- **Sending a crash report** (the crash window's Send, or the launcher's "send automatically"). The broker posts the
  report file to the address in the game folder's `longshot_version.txt`, which it read itself before the game was
  confined, over https, with no redirect followed; at most three a run, 8 MiB each, one at a time.
- **The session bus's filter**: a few calls of the screensaver's and gamemode's, nothing else ([below](#the-session-bus)).
- **Opening a link or a folder** (the crash window's Report manually and Open the log folder): https links under the
  crash window's issue address and Longshot's own pages; folders and `.txt`, `.json` and `.log` files under the game
  folder's `logs/` and `bug-reports/` (links followed first, so one pointing out of them is refused); one a second.
  Nothing else: opening an arbitrary file would let `xdg-open` run a program.
- **Keeping the crash window alive.** The crash window's helper asks it to move itself (and the broker) into a systemd
  scope of their own, so an out-of-memory stop of the game's scope does not end them: only for the game and processes it
  started, at most four a run.
- **Mods' network** (`longshot/net`, spec 9.4). The game asks for a channel of its own, one at a time, and the broker runs
  mods' network engine on it, on a thread of its own: every grant, origin, address rule, pin and limit is checked there,
  as it is in-process ([broker-net.md](broker-net.md#what-runs-where)). libcurl is loaded only when a mod first uses the
  network. A confined game never runs the engine itself: with no broker, a mod's connection is refused as `unavailable`.

It talks over a socket pair the game keeps (and one more for the crash window's helper): framed messages of at most
16 KiB, a file descriptor beside a message where one is needed (the report, Discord's stream), and a peer that sends a
malformed frame, an empty one or two descriptors loses its channel (`host/broker_frame.h`). It ends when the game and the
crash window have both gone. A restart from the Insert menu hands the same broker to the new run, which is confined
already and is not confined a second time.

Co-op does not exist yet; its sockets will live here too. The updater is the launcher's, which is not confined.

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

Without a broker (an unconfined run, Windows) the renderer does both itself, as before.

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
Landlock ABI 9 the real bus is still reachable by a game that connects to it on purpose ([what stays open](#what-stays-open));
the libraries the game uses find the filter first either way.

With no session bus (no `DBUS_SESSION_BUS_ADDRESS` naming a UNIX socket, or no `XDG_RUNTIME_DIR`) there is no filter, and
the log says so.

## Windows

Not confined yet: the log says `sandbox: not on Windows yet`. The plan (`host/sandbox_windows.c`): the game relaunches
itself into an AppContainer with no capabilities (so no network), the first process staying outside as the broker; the
launcher grants the container the game folder (read) and the user folder and caches (write) at install. Vulkan, sound,
controllers and overlays inside an AppContainer have not been tried yet; the Test Farm's sandbox check is where they will
be.

## For contributors

- `host/sandbox_plan.h`: the decisions, plain C (when, the ABI plan, the rules, the seccomp filter); `host/json_keys.h`, the
  strict JSON reading the broker's checks and the `mod.json` check share.
- `host/sandbox_linux.c`: finds the folders and files, makes the ones the rules name, applies the plan, keeps the log
  lines. `tests/test_sandbox_linux.py` builds it over a stand-in kernel.
- `host/broker.c`, `host/broker.h`, `host/broker_frame.h`: the broker, its client calls, its messages;
  `tests/test_broker_frame.py`.
- A new folder the game writes: add it to `sbx_game_subdirs` or `sbx_user_subdirs` (it is made before the rules), and to
  the table above. A file at the top of a folder the game does not write: a `writable_file` in `hos_sandbox_start`, made
  first if missing. A device: its class in `sbx_dev_dirs`, never a whole `/dev`. A socket: only a server the game needs,
  never a bus.
- Something new that needs the network or the desktop: a new broker message type, with its own limits, never a hole in
  the sandbox. A call on the session bus: a row of `DBP_ALLOWED` in `host/dbus_proxy.h` (its destination, path,
  interface, member and signature, all exact), the table above, and its case in `tests/test_dbus_proxy.py`.
- `host/dbus_proxy.h`: the bus filter's reading of the D-Bus format, its list, its authentication, as plain C;
  `host/broker_dbus.c`, its socket and loop; `tests/test_dbus_proxy.py`.
