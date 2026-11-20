# System mods

A **system mod** is a script mod that ships with Longshot. It is in the repository under
[`modapi/system/<name>/`](../../modapi/system), and every build installs it into the game folder. A new Longshot release
brings its new version. Its id is `system/<name>`. It is written against the same API as every other mod and tested
the same way, in the fake game.

The first one is [`system/mod-inspector`](#the-mod-inspector), a debugger and profiler of the mods that run. The second is
[`system/discord`](#the-discord-status), the player's Discord status. A later one may be the settings menu.

**Contents:** [What is different](#what-is-different) · [Trust](#trust-the-builds-hash-not-the-manifest) ·
[System-only permissions](#system-only-permissions) · [On, off and required](#on-off-and-required) ·
[The longshot/mods API for system mods](#the-longshotmods-api-for-system-mods) · [The mod inspector](#the-mod-inspector) ·
[The Discord status](#the-discord-status) · [Making one](#making-a-system-mod) · [For contributors](#for-contributors)

## What is different

| | A mod the player installs | A system mod |
|---|---|---|
| Where it comes from | the portal, a file, a folder in `mods/` | Longshot's own build |
| Where it is | `mods/<owner>/<name>/` or a package | `<game folder>/system_mods/<name>/`, never `mods/` |
| Id | `owner/name`, `local/...` | `system/<name>`. A mod the player installs that names a `system/` id is refused |
| `mods.json` | its entry: order, switch, version, grants | its switch only, and only once the player changes it. Its files are never named there |
| Permissions | asked for at the prompt | granted without a prompt: everything its manifest lists |
| System-only permissions | never | `mods.inspect`, `mods.control`, `presence` |
| Order | the player's | first, before every mod of the player's. It cannot be moved |
| Uninstalling | the player's | not possible. It can be switched off unless it is `required` |
| Budgets, faults, sandbox | [the same](scripting.md#the-limits) | the same. A fault is logged as an error that names it as a bug in Longshot |
| Dev mode | reloaded when its files change | never reloaded or watched. Its files are checked again before each start |

## Trust: the build's hash, not the manifest

The game never takes a mod's word that it is a system mod. A folder of `system_mods/` is one only when both of these hold:

1. **Its name is in the build's table.** `python -I modapi/generate.py` writes
   [`host/modapi/system_mods.h`](../../host/modapi/system_mods.h) from the checkout's `modapi/system/`. The header
   holds each system mod's name, the hash of its shipped files, and its `system` defaults. That table is compiled into
   the game.
2. **Its files hash to the table's entry.** The hash is sha256 over `<path>\n<sha256 of the file>\n` for each file,
   with the paths sorted bytewise ([`nx2/system_mods.py`](../../nx2/system_mods.py) `tree_hash`;
   [`host/modapi/system.c`](../../host/modapi/system.c) computes the same). Any of these fails the check: a file that
   was added, changed or removed, a link, or a hidden file.

The same table is in the game folder's `longshot_version.txt`, as a line
`system_mods=<name>:<sha256>:<flags>,...` (`<flags>`: 1 on, 2 always, 4 required, 8 the Discord status's
"with-presence"), so the launcher can check a system mod's
folder the way the game does without starting it ([the line](../dev/reference/mods.md#what-the-build-stamps-for-the-launcher)).

Only then is its `mod.json` read, by the one reader that accepts a `system/` id (`MOD_MANIFEST_SYSTEM`), and its id must
be `system/<name>`. The hash is checked again each time the mod starts (a restart, Start again), so a file changed while
the game runs never runs with the mod's trust.

What is refused, and how it shows:

| What | What happens |
|---|---|
| A folder in `system_mods/` that is not in the table (copied in by hand) | never read. The log says, as an error, that it is not one of this Longshot's built-in mods |
| A system mod whose files were changed | a row in the Mods tab's Built in group that never loads, saying why. An error in the log |
| A mod in `mods/` whose id is `system/...` | refused by the manifest reader: it is `local/<its path>`, and never loads |
| A mod in `mods/` that lists `mods.inspect`, `mods.control` or `presence` | never starts, granted or not. Its row says "it asks for mods.inspect, which only Longshot's built-in mods may hold" |

Whoever can write the game folder can also change the game itself, so this check cannot stop that. What it stops is a
mod the player installs, or copies in, passing for one of Longshot's own.

## System-only permissions

| Permission | The player would be told | What needs it |
|---|---|---|
| `mods.inspect` | Can see how your other mods run: their time, memory, faults and log | `inspect()`, `logs()` of `longshot/mods` |
| `mods.control` | Can restart your other mods and switch them on and off | `restart()`, `setEnabled()`, `reload()` of `longshot/mods` |
| `presence` | Can show what you are playing in your Discord status | `set()`, `clear()`, `options()` of [`longshot/presence`](#the-discord-status) |

They are in the [permission table](permissions.md), marked *system mods only*. A system mod is never asked about them:
it holds what its manifest lists. The host checks each call in C (`host/modapi/inspect.c`, `host/modapi/presence.c`).
The check needs both a system mod and the grant, so a mod that is not a system mod cannot call them, whatever it holds.

## On, off and required

A system mod's `mod.json` says when it is on, in a `system` object (only a system mod's is read):

```json
"system": { "enabled": "with-mods", "required": false }
```

| `enabled` | Means |
|---|---|
| `"with-mods"` (the default) | on when the player has at least one mod of their own. In a game with no mods it is not even read, so a game without mods still starts nothing of the mod system ([gate 5](../dev/reference/parity-gates.md#gate-5-nothing-started)) |
| `"always"` | on in every game, with mods or without. Kept for a system mod every player needs, such as the settings menu. The first one changes gate 5 |
| `"off"` | off until the player switches it on |
| `"with-presence"` | the [Discord status](#the-discord-status)'s, and only for a mod that lists `presence`: found at the start of every game while the status may run (`HOS_DISCORD` not `0`), with mods or without, but started only while a Discord client answers on this PC and the Insert menu's **Gameplay > Discord status** is on, and stopped when either goes. Its switch is that row; the Mods tab shows it and cannot switch it. It cannot be `required` |

`required: true` means the player cannot switch it off. No system mod is required yet. The player switches a system mod
in the Mods tab's **Built in** group, which comes before their own mods (under **Your mods**). The switch takes effect
at once, as for any script mod with nothing a start makes ([lifecycle](lifecycle.md)). `mods.json` gets the mod's entry
(`{ "id": "system/mod-inspector", "enabled": false }`) only once the player changes the switch. Until then the manifest's
default holds, including a later release's.

Safe start (`HOS_NO_MODS=1`) loads no mod at all, system mods included, but for the
[Discord status](#the-discord-status)'s `system/discord`, which keeps running there as it did before it was a mod.

## The longshot/mods API for system mods

```ts
import { inspect, logs, restart, setEnabled, reload } from "longshot/mods";
```

| Member | Permission | Gives |
|---|---|---|
| `inspect()` | `mods.inspect` | A frozen `ModsSnapshot`: every mod the game has a row of (system mods first), each with its state, its script's time (the last frame, over a second, the most, the budget used, its last 120 frames), faults and warnings, the last fault and where its time went, `lastSlow` (its last frame over the 2 ms warning, warned or faulted, as numbers: `frame`, `faulted`, `cpuMs`, `wallMs`, `apiMs`, `apiCalls`, `calls` (the costliest 8 of the API's calls by name: `{ name, ms, count }`), `gcMs`, `gcRuns`, `ownMs`, `pageFaults` (null where not counted); null before one), heap and collector, subscriptions, its UI's nodes and ops, and its claims; and `native`, a native mod's time (its main-thread callbacks' CPU time in the last frame, over a second and the most, its hook sites' time and count, all of it since the start; `null` without native code), with the snapshot's `nativeMs`, every native mod's last frame together. There is one snapshot per frame: the same object for the rest of that frame |
| `logs(id)` | `mods.inspect` | That mod's last 50 lines: its log, its faults, its stop (`{ frame, level, text }`) |
| `restart(id)` | `mods.control` | Starts again a mod that was stopped by its faults, or whose entry failed (true), at the next frame |
| `setEnabled(id, on)` | `mods.control` | The Mods tab's switch, kept in `mods.json`. It returns false for a required system mod switched off, and for a mod whose code waits for the player's acceptance. A mod that lacks a grant gets the prompt first, as from the tab |
| `reload(id)` | `mods.control` | A dev-mode reload of a folder mod (true when there is one to make) |

An id that is no mod's is `ArgumentError`. A call without the permission is `PermissionError`. The types are in
`@longshot/api` (`InspectedMod`, `ModsSnapshot`, `ModLogLine`, `SlowFrame`).

**What it costs.** The numbers are counters the runtime keeps anyway at each frame's end (`host/modapi/runtime.c`):
a ring of the last 120 frames' times, the frames over the warning, the collector's time, and the last fault's breakdown.
`lastSlow` is that frame's cost
counters (`ModRtCost`, which the budget keeps to say where a slow moment's time went), copied at the frame's end only when
the frame was over the warning (`runtime.c` `modrt_slow_keep`). A native mod's time is what its loader measures anyway to warn about slow callbacks (`host/modapi/native_core.c`),
summed at each frame point. Nothing more is measured. `inspect()` builds its snapshot only when it is called, at most once per frame. The log lines
are copied as they are written, at most 100 a second per mod.

## The mod inspector

`system/mod-inspector` is on whenever the player has a mod. Its key opens its window: **F8** until the player binds
another in its page of the Mods tab (with dev mode on, the [dev overlay](dev.md#the-dev-overlay) then gives plain F8 up
and keeps Shift+F8, its reload of every folder mod). The window opens without the focus, so the game keeps its input
and F8 closes it again; a click on it gives it the keyboard and the controller (the arrows or the D-pad move between
its controls, Enter or A presses, Esc or B closes it). Its header says the mods' time this frame and over a second, and
has **Pause**, which holds the numbers still to read a spike, and **Size** (Compact, Normal, Large; Custom once resized).
The player drags it by its title bar and resizes it by its corner. It has four tabs:

| Tab | Shows |
|---|---|
| **Overview** | every mod in a table: its name, its state (running, starting, waiting for permissions, stopped by faults, did not start, off, not loaded), its script's time this frame, over a second and the most, a bar of the frame's budget it used, its faults / frames over the 2 ms warning, its heap; a totals row (the mods' time against the 4 ms all of them may take). A column's header sorts by it, the most first (a name: A first); again turns the order round; again is the load order. Choosing a row opens its Mod tab |
| **Mod** | one mod (its picker moves to another): its state and why, **Restart** for a mod stopped by its faults, **Turn off** or **Turn on** (not the inspector's own, nor a required system mod off), **Reload** in dev mode; a graph of its last 120 frames, a bar each, amber past the 2 ms warning and red past the 5 ms a callback may, with the warning, the callback's and the 8 ms fault's lines; the mouse over the graph reads the frame under it, and a click marks it; for the keyboard and the controller, **Frames ago** (a slider), **Slowest** and **Newest** mark a frame and say its time; its numbers (this frame, over a second, the most, the budget used, heap, collector, subscriptions, UI nodes and ops, faults, frames over the warning, claims, its switch); its native code's time (a native mod); its last fault, and its last slow frame (`lastSlow`: over the warning or a fault for time) as bars: each of the API's costliest calls by name, the API's other calls, the collector, its own JavaScript, with its CPU and wall-clock time and major page faults; its log, level-coloured, with **Show** (everything, info and up, warnings and errors, errors) |
| **Log** | every mod's last lines together by frame (the newest 200; each mod keeps its last 50), with **Mod** and **Show** filters |
| **Frame** | every mod's last 120 frames stacked, the six of the most time over a second by name and the rest together, with the 4 ms all-mods warning; the mouse reads a frame's total, a click or **Frames ago** marks one, and each mod's time in it is listed |

The window remembers its place, size, tab, sort, the mod shown and the filters, in its own `storage.global` (the key
`view`), and opens where the player left it (the game's cascade place until then).

Its setting **Corner line** shows `mods: 1.2 ms, 0 faults` in the screen's top right corner, always.

**What it costs.** With the window closed it costs next to nothing: it is unmounted, nothing of it is fetched or sent,
and only its key's action runs. While it is open it reads `inspect()` four times a second (the corner line twice a
second), and `logs()` only for the tab that shows them; only the tab shown has its content. The graphs are draw lists
made from the snapshot's history at each read, a command a frame and a mod at most (some 130 for the Mod tab's, under
860 for the Frame tab's seven series), sent only when they changed. Sizes are virtual px of the 1920x1080 screen, scaled
to the picture, so the window takes the same share of a 4K screen and reads the same. Its source is
[`modapi/system/mod-inspector/src/main.ts`](../../modapi/system/mod-inspector/src/main.ts), TypeScript that the
game compiles as it loads it, as any mod's (the game build installs `src/` itself, with no Node), and its tests are in
`test/`, against the fake game.

## The Discord status

`system/discord` is the player's Discord status (Rich Presence): "Playing Longshot" and the time played, and under it
where Link is and his age over his hearts, Gold Skulltula tokens and pieces of heart ("Kakariko Village - Adult" over
"❤️ 2.75/3 · 🕷️ 12 · 💗 2"), or the version on the title screen ("v3.0.0 RC7"). It was the engine's own C until
2026-11-20, and says the same texts byte for byte: its tests hold a table of what that C said for 270 states, every
map and 500-odd templates (`modapi/system/discord/test/golden.json`, made from the C before it was deleted).

The work is split where the trust is:

| | Where | What |
|---|---|---|
| What the status says | the mod: `src/main.ts` gathers, `src/status.ts` writes | the place from `game.state().map` (in English: its table of the game's 80 maps), the age, `player.state()`'s `life`, `maxLife`, `rupees`, `skulltulas` and `heartPieces`, `longshot.version.longshot`; the player's own templates (`presence.options()`); Link "in a map" while he was seen in the last 90 s (the pause menu, a cutscene and a load keep him out a while). It looks every 2 s and at each `mapLoaded`, and calls `presence.set()` only when the activity changed |
| The connection | the host, `host/discord_rpc.c` | Discord's local IPC (`discord-ipc-0..9`: a pipe on Windows, a socket elsewhere, through the sandbox's broker when the game is confined), the application id (`discord_app_id=`), the rate: a change written within 15 s and never more often, the last again every 60 s |
| Discord's rules | the host, `host/discord_activity.c` | a line cut to 128 bytes at a whole letter and left out under 2, a picture that is an art asset's key or an `https://` link (else `longshot`), the JSON escaped |

```ts
import presence from "longshot/presence";
presence.set({ details, state, largeImage, largeText, startTimestamp });   // true while Discord is connected
presence.clear();
presence.options();   // { text, image, imageText, gameStarted }: longshot_options.ini's discord_*= lines, null when absent
```

`set()` and `clear()` only keep the activity, a copy under a short lock: the transport's thread writes the last one
kept, so a mod that called them every frame would cost a copy and send nothing more. A text over 1,024 bytes is a
`LimitError`.

**Its switch is the Insert menu's row.** Gameplay > **Discord status** (`discord_status=` in `longshot_options.ini`, on
by default, kept by presets as it was) is the one switch, as before the mod: the Mods tab's Built in group shows
`system/discord` with "Runs while Discord runs on this PC and the Insert menu's Gameplay > Discord status is on", and
its switch there does nothing. The row stays the switch, not the Mods tab, because the status has always been a setting of
every player's, mods or none: a player with no mods never opens the Mods tab, the key keeps every player's choice, and
the transport must read it before it tries any connection.

**What it costs.**

- The row off (or `HOS_DISCORD=0`, as the parity gates' runs set): no connection is ever tried, and the mod never runs.
  With `HOS_DISCORD=0` it is not even found at the start.
- The row on, Discord not running: one try at Discord's IPC every 15 s on the transport's own thread, as before. The mod
  is found at the start (its three files hashed and its manifest read, with no mod of the player's too: nothing of
  `mods.json`, the file layers or `modcache/`), but no runtime is made and no phase of the frame is hooked for it.
- Discord running: the mod's runtime, a look every 2 s and at each map loaded.

**Safe start** (`HOS_NO_MODS=1`) keeps the Discord status: it loads `system/discord` alone, under the same rules (the row,
`HOS_DISCORD`, a Discord client), and no other system mod and none of the player's. `mods.json` is neither read nor
written.

The texts are English, as the engine's were: the places' usual names, "Child" and "Adult". The player's templates are
theirs to translate (`discord_text=`).

## Making a system mod

1. Put it in `modapi/system/<name>/`: `mod.json` with `"id": "system/<name>"` and its `system` object, its TypeScript in
   `src/` with a `tsconfig.json` (the mod inspector's: checked against the checkout's own `@longshot/api`, no npm
   install), and `test/`. `src/` is what ships and what the game runs (it compiles it as it loads it): `mod.json`'s
   `entry` is `src/main.ts`. Everything is shipped but the top-level `test/`, `node_modules/`, `package.json`,
   `package-lock.json`, `tsconfig.json`, `longshot-env.d.ts` and names starting with `.`; so the trust table's hash
   covers the sources the game runs.
2. Test it with `longshot-mod test` in its folder. The fake game trusts a mod as a system mod by its folder
   (`modapi/system/<name>` of a checkout). It gives `inspect()` the numbers a test sets (`game.modStats(id, {...})`,
   a stand-in's log lines for `logs()`: `{ logs: [{ frame, level, text }] }`, and its `lastSlow`, what is left out
   worked out as the host does).
   It records what `mods.control` asked (`game.controls`) without switching anything.
   `tests/test_modapi_schema.py` runs every system mod's tests with the examples'.
3. After a change, run `python -I modapi/generate.py` (and `longshot-mod check` for the types). Every change to a system mod's files changes its hash in
   `host/modapi/system_mods.h`, and `--check` fails until the header is written again. The header is part of the game
   build, so testing a change in the game takes a pack (`dev.py pack`, `dev.py rt`), as any change of `host/` does.
4. A menu row of its own is not needed: its declared settings are its page in the Mods tab.

## For contributors

- **Install.** `nx2/make_game.py` `ship_system_mods` copies them into `system_mods/` at every build, through
  `nx2/system_mods.py` `install`. It removes what is no longer shipped. The launcher's builds run `make_game.py`, and
  the builder and the AppImage carry `modapi/system/`. A dev runtime gets them from its base, and a pack carries the
  changed files (`generated_changes`).
- **Loader.** `host/modapi/system.c` scans and checks the folder. `host/modapi/loader.c` `modrt_found_system` makes the
  row: its grants, its required flag, the system-only refusal for every other row, the check again at each start, no dev
  watch. `host/mods.c` puts system mods first, keeps them from being moved, and writes their switch only once changed.
  The Mods tab (`gpu/vk/vk_menu.cpp` `mod_lines`) groups them under **Built in**, by their `system/` id: only the
  loader gives one.
- **The Discord status.** `host/discord_rpc.c` is the transport (`hos_discord_step`, every 500 ms on its thread), and
  switches the mod with `modrt_presence_switch` (`host/modapi/loader.c`: a live switch, as the Mods tab's; kept when it
  comes before the start listed the rows). `host/modapi/system.c` finds a `MODRT_SYSTEM_PRESENCE` mod while
  `HOS_DISCORD` lets the status run; `host/mods.c` puts it off at the start, refuses the tab's switch of it, and with no
  mod of the player's makes only the system mods' rows. `host/modapi/presence.c` is `longshot/presence`; the fake game's
  is `lib/fake-presence.js`. `tests/test_discord_activity.py`: the transport against a fake Discord (the row off, Discord
  absent, the rate, Discord gone) and Discord's frame. `tests/test_modrt.py` `check_presence`: the mod found and not
  started, started and stopped by the transport, `set()`/`options()`/`clear()`, and a player's mod asking for `presence`
  refused. The mod's own tests: `modapi/system/discord/test/`.
- **Tests.** `tests/test_modrt.py` `check_system`: a trusted system mod with `inspect()` from the C counters, `logs()`,
  `setEnabled()`; a mod the player installs asking for `mods.inspect` (and an optional `mods.control`) refused; a
  `system/` id in `mods/` refused; a folder copied into `system_mods/` never loaded; a file added refused; a file changed
  after the start's check refused at start. `tests/test_mods_menu.py`: the Built in group. `tests/mod_vectors`: a
  `system/` id refused by the manifest reader. The inspector's own tests: `modapi/system/mod-inspector/test/`.
