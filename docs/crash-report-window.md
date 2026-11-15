# Send to the team: a crash report from the crash window

The window the game shows after a crash ([development.md](development.md#the-window-after-a-crash),
`host/hos_crash_dialog.c`) has **Report**: a text report the player pastes into an issue form themselves. This adds
**Send to the team**: the same crash, as a short structured report the player is shown in full, sent only when they
press **Send**. It goes to Longshot-api's telemetry service, which posts it on
[#81](https://git.magicbean.dev/MagicBeanDev/Longshot/issues/81) (one comment per crash, its repeats counted there) and
counts it for Grafana. This is the in-game half of #81.

## What the player sees

1. The crash window, as before, with **Send to the team** first: **Send to the team**, **Report**, **Open the log
   folder**, **Close**. It is there only for a crash record (an unclean end has no crash to report), for a build made
   by the Longshot Launcher (`sender=` in `longshot_version.txt`, below), and until the report has been sent.
2. **Send to the team** shows what would go, and nothing else: the version, whether it is a release build, the system,
   the renderer, the graphics card, the CPU and RAM, the map, how many settings and how many changed, the crash in one
   line, its first lines, and how many log lines go with it. **Show all of it** opens the report itself, every field as
   it is sent (`bug-reports/pending/sending-<record>.json`). **Send** sends that file as it is; **Cancel** sends
   nothing.
3. Then **Sent** (with **Open it**: the report's comment on #81) or **Not sent** and why (the server busy or not reached,
   or the report refused), with **Try again**. The window comes back after either, for Report or the log folder.

A report that was sent leaves its answer in `bug-reports/sent/<record>` (the newest 50), so Send is not offered for it
again. The report's own files in `bug-reports/pending/sending-*` are removed once the window is done.

## How it fits together

The game folder has no Python, so the window doesn't build the report itself: the launcher does, with the build's own
`nx2/crash_report.py`.

| Part | What it does |
|---|---|
| `host/hos_crash_dialog.c` | the button, the boxes, and starting the launcher: `<sender> --crash-preview <folder> <record> <payload.json> <shown.txt>` (at most 30 s), then `<sender> --crash-send <folder> <record> <payload.json> <answer.txt>` (at most 60 s). `spawn_exe` starts it as it starts its own helper: no console, no handle of the game's, output to nowhere. What decides (the sender, whether to offer it, the answer's box) is in `host/hos_crash_dialog.h` |
| `nx2/make_game.py` | writes `sender=<path>` into `longshot_version.txt` from `LONGSHOT_CRASH_SENDER`, which the Longshot Launcher alone sets (to itself), so a build from a command-line builder has no Send. Also `source=`, for the release flag (below) |
| the Longshot Launcher | `--crash-preview` and `--crash-send`, answered without a window: it finds the folder's own version's tools and runs `crash_report.py` with their Python, in the game's environment (LongshotLauncher's `Core/CrashReports.cs`) |
| `nx2/crash_report.py` | `--record <name> --preview <payload.json> <shown.txt>`: the report and the window's text of it, nothing sent; `--record <name> --send-file <payload.json> --answer <answer.txt>`: posts the file and writes the answer as `key: value` lines (`sent`, `said`, `link`), as the window reads records |
| `nx2/addresses.ini` | `crash_reports` (Longshot-api's `https://api.magicbean.gmatte.xyz/telemetry/crash`) and `crash_issue` (#81, where Open it may go: only that issue or one of its comments), read through `nx2/addresses.py` |

The report is made from what is on disk, never from the crashed process:

- the crash record (`bug-reports/pending/crash-<UTC>.txt`, `host/hos_crash_record.c`): its `run_id` names the run;
- that run's log, found by its `run_id:` line in `logs/` (or beside the game, from before `logs/`), also after the game
  started again (`longshot_log.1.txt` to `.4.txt`);
- `longshot_options.ini` and `longshot_defaults.ini`, and `longshot_version.txt`'s `source=`.

The game logs what the report needs at startup, worded as the Insert menu's Bug report words it: `report: renderer`
(the back end that started, `host/rx_backend.c`), and from the renderer (`gpu/vk/vk_main.cpp`) `report: gpu`,
`report: cpu` (with the RAM) and `report: os`.

## Out of memory (Linux)

The kernel's out-of-memory killer ends the game with SIGKILL, so no crash handler runs: the end is unclean. systemd then
stops the scope the game ran in (`DefaultOOMPolicy=stop`), and everything in it with it, which on its own would take the
crash window's helper too: the player would see nothing. So `host/hos_crash_dialog.c`'s helper:

- reads the game's cgroup's `memory.events` (`oom_kill`, the processes any OOM killer took there) when it starts, and
  again the moment the game ends: when it grew, it writes `oom_kill: yes` into the run's unclean record, and the window
  says the PC ran out of memory;
- moves itself into a scope of its own (`longshot-crash-<pid>.scope`, the user manager's `StartTransientUnit` through
  `busctl`) before it waits, so stopping the game's scope leaves it running. A Flatpak keeps its processes in its own
  scope, so there it can't;
- holds SIGTERM back from the wait until the record is written, so a stop of the scope it is still in comes after;
- lists an out-of-memory end as shown only once its window is done. A helper that systemd stopped with the game leaves it
  unlisted, and the next start shows it (`hos_crash_show_at_start`: crash records and out-of-memory ends, never another
  unclean end).

Tested in the game with `systemd-run --user --scope -p MemoryMax=1200M -p MemorySwapMax=0 -p OOMPolicy=stop`: the window
right after the kill, and, with `busctl` out of reach (as in a Flatpak), at the next start.

## What a report holds, and what it never holds

The fields are the ones the relay takes (Longshot-api's `telemetry/crash/report.go`), each capped there:

| Field | From |
|---|---|
| `version` | the log's first line, `longshot <version> (source <fingerprint>)`; letters, digits and `.+_-`, 40 at most |
| `release` | [below](#the-release-flag) |
| `os`, `cpu`, `gpu`, `renderer` | the log's `report:` lines; `os` and `cpu` from this PC when the renderer never started |
| `map` | the last `map:` line before the crash; before any, "Preparing shaders" (from the shaders' first progress line to "the shaders took") or "Title and intro", the names the performance summary uses |
| `options` | every setting in `longshot_options.ini`, defaults included, the changed ones first, as `key=value` lines (4000 characters at most); without an options file yet, the defaults file's |
| `crash` | the `CRASH:` lines: the exception, the host backtrace, the thread, the guest backtrace (80 at most); a place in a library is its module's name, not its path |
| `log_tail` | the 150 log lines before the first `CRASH:` line, 300 characters each at most |

**Never sent:**

- the register rows (`CRASH:   x0 …`) and the memory rows (`CRASH: [x0+0x000] …`): they hold the game's memory, and
  nothing made from the game leaves the PC (CONTRIBUTING.md);
- from `longshot_options.ini`: the key and pad bindings, the microphone's name, the hardware hashes (`auto_for`,
  `auto_tuned`) and any line the game doesn't write itself;
- the names of the player's audio devices in the log;
- game files, saves, keys, `work/`, minidumps;
- the user's name and home: `/home/<name>`, `/Users/<name>`, `C:\Users\<name>` and Wine's `Z:\home\<name>` become `~`
  and `%USERPROFILE%`, and the user's name elsewhere, as a word of its own (three letters or more), `<user>`. The relay
  does it again, as a second line of defence.

### The release flag

`release` is true when the version is a channel's (`X.Y.Z`, `X.Y.Z-rc.N`, `nightly-N-<hex>`:
[versioning.md](versioning.md)) and the log's fingerprint is `longshot_version.txt`'s `source=`. `make_game.py` writes
`source=` only for packaged tools (their version comes from their `VERSION` or `version.txt`; a checkout has neither),
with the fingerprint of the sources it built from. So a build from a checkout, or a log from another build of the
folder, is not a release.

It says the build came from a release's tools, not that nobody edited them: the fingerprint is taken when the game is
built. Stamping it when the tools are packaged, in the signed `VERSION`, would close that, and is left for later. Either
way it is a label for sorting, not a proof: anyone can post `"release": true` by hand. The relay heads a report that
isn't from a release `[not a release]`.

## Tests (no game needed)

- `tests/test_crash_report.py`: the report from a made-up folder in a made-up home: the relay's fields within its limits,
  nothing from the game's memory, no home folder or user name (Linux, Windows and Wine paths), every setting and none of
  the private ones, the release flag, the run's log by its id in `logs/` or beside the game, a record that isn't a crash
  or whose log is gone, `--preview`'s payload and text, `--send-file`'s answer, sent once, and the addresses in
  `nx2/addresses.ini` only.
- `tests/test_crash_dialog.py`: the sender from the stamp, when Send is offered, the answer's box, and a real run of the
  helper after a crash with a stand-in for the launcher: the report shown, Show all of it, Send, Open it, then the window
  without Send; and a send that didn't go through, with Try again and Send still offered.
- LongshotLauncher's `tests/launcher_core`: the two commands' arguments, the tools they pick and their environment.
