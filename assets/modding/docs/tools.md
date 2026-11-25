# The tools: longshot mod

The game is the mod tool. Its exe answers `longshot mod <command>`, and runs mod-tools' JavaScript inside itself, from
the game folder's `sdk/tools/`, so a game the launcher built is all a mod author needs: no Node, Python, npm or
checkout. None of the commands sends anything anywhere: the mod portal does not exist yet (it is milestone M12 of the
[plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan)), and where a command will need it, it
says so and stops. `longshot mod help` lists every command and its options.

`longshot` is the game folder's `bin/longshot` (Linux: `./longshot` in the folder too); on Windows, `bin\longshot.exe`,
or `longshot.exe` in the game folder, which hands `mod`, `--version` and `--help` to it (with its arguments, the folder
you are in, your console and your pipes or files) and gives back its exit code. `longshot mod where` prints its exact
path as `exe`.

On Windows the game is a windowed program, so a terminal does not wait for it by itself: in cmd, `start /wait /b
longshot.exe mod check`; in PowerShell, end the line with `| Write-Output` (a pipe, which it waits for); a tool that reads
its output through a pipe, as an agent's does, waits already. The output goes where the caller points it (a pipe or a
file), else to the console it was started from.

| Command | What it does | Needs |
|---|---|---|
| `where [--json]`, `doctor` | Where the game, its mods, saves, logs, SDK, Dev profile and the running game are; what is missing | the game |
| `new <name>` | A new mod in the game's `mods/<owner>/<name>/` | the game |
| `run`, `attach`, `status`, `reload`, [`restart`](#restart), `log`, `stop` | The game in its Dev profile with the control bridge, and its mods while it runs | the game |
| [`eval`](#eval) | Code run in a running mod's own runtime, its value printed | the game, run with `run --eval` |
| `test --live` | The mod's tests in the running game, which goes on running ([testing](testing.md#in-the-running-game-test---live)) | the game, run with `run` |
| [`shot`, `press`, `stick`, `sequence`, `teleport`, `wait`, `raw`](#seeing-and-driving-the-game) | A screenshot, presses, a wait, any request of the control bridge | the game, run with `run` |
| [`allow`](#allow) | A mod on in the Dev profile's list with its safe permissions, for a person at a terminal | the game, closed |
| [`data`](#data) | Your own game's names (actors, maps, items, flags, songs, sounds, texts, models, textures, tables) as JSON, on your PC alone | the game |
| `check` | mod.json, the modules compiled with the game's compiler and linked as the game links them, the mod's images and glTF files, and the types | the game; `tsc` 7 for the types (optional) |
| `lint`, `pack` | [lint](#lint): what the game, the launcher and the portal would say; [pack](scripting.md#the-dev-loop): the `.lsmod` | the game |
| [`dev`](#dev) | Each change checked, and the running game asked to reload it; its log lines | the game |
| `test` | The mod's tests against the fake game, run in the game's own engine (QuickJS) and compiler ([testing](testing.md)) | the game |
| `test --game` | The mod's tests in the game's test mode ([testing](testing.md)) | the game |
| [`types`](#types), [`add`](#add), [`publish --dry-run`](#publish), [`anim`, `skeleton`](#anim-and-skeleton) | Types from mod.json and your game's files, dependencies, a release record, animations | the game; `tsc` for a library's `mod.d.ts` |
| [`shaders`](#shaders-and-sites-port-node) | A screen effect's `.glsl` compiled with glslang | **Node**, glslang |
| [`sites port`](#sites-port) | An unsafe mod's hook sites found in another build | **Node**, a checkout's Python |

The two Node ones say so when the game is asked for them, and where to get Node: they run with `longshot-mod`, the
npm package's wrapper of the same tools, from a Longshot checkout ([below](#from-a-checkout-longshot-mod-on-node)).

**`tsc`** (TypeScript 7) is the type checker only, and optional: `check` and `dev` take the mod's own (its
`node_modules/typescript`: `npm i -D typescript@7.0.2` in the mod's folder), else `LONGSHOT_TSC`, else a `tsc` on the
PATH (`npm i -g typescript@7.0.2`), never one in a folder above the mod's ([checking types](scripting.md#checking-types)).
Under the game they run TypeScript 7's native program, which npm installs beside the package, so no Node runs it.
Without one, `check` says the types were not checked and checks the rest. Nothing is built: the game compiles a mod's
TypeScript itself. `check` and `dev` print which compiler and `tsc` they took: `using oxc 0.157.0 from the game's own
compiler (...)`, `using typescript 7.0.2 from the mod's node_modules (...)`.

## The game's own commands

- `where [--json]`: the game folder, its version and mods API, the SDK (`sdk/`: these docs, the types, the examples),
  `mods/`, the player's user folder, the Dev profile, the logs, the running game and the tools found.
- `doctor`: the same as checks, each with what to do.
- `new <name> [--owner NAME] [--title TEXT]`: a mod in `mods/<owner>/<name>/` (owner `local` unless given): `mod.json`,
  `src/main.ts`, a test, `tsconfig.json` with the SDK's types copied into `.longshot/types/`, `.longshot-mod.json`
  naming the game, `.gitignore`, a README, and `AGENTS.md` (with `CLAUDE.md`) for [a coding agent](agents.md).
- `run [--no-seed] [--eval] [--wait SECONDS]`: the game in its Dev profile, the profile folder `dev/` of the game
  folder (`LONGSHOT_PROFILE`): its own list and trust file (`dev/profile.json`, `dev/trust.json`), its own user folder
  (`dev/user/`, seeded once with a copy of the player's newest save and settings), each folder in the game folder's
  `mods/` as a development mod (`LONGSHOT_DEV_MODS`: on, never written into the list), dev mode (`--mod-dev`), `HOS_SANDBOX=1`, the control bridge on a private socket, and the
  switches of the launcher's start from the game folder's `launch.json` (never a `HOS_CONTROL` one: `run` sets those
  itself). `--eval` sets `HOS_CONTROL_EVAL=1` too, which [`eval`](#eval) needs. It waits until the game answers.
- `attach`, `status [--json]`: the game `run` started, its mods' state and faults, a question that waits for the player.
- `reload [id]`, [`restart [id] [--manifest]`](#restart), `log [id] [--follow] [--lines N]`, `stop`: a folder mod loaded
  again, started again from its entry, its last lines and then the new ones, the game closed. `id` defaults to the
  `mod.json` of the folder here (or of `--mod DIR`).
- [`eval <code> | -f FILE`](#eval): code run in a running mod's own runtime, behind five gates.
- [`shot`, `press`, `stick`, `sequence`, `teleport`, `wait`, `raw`](#seeing-and-driving-the-game): the control bridge's
  own commands.
- [`allow <id>`](#allow): for a person at a terminal, with the game closed.
- [`data [--json] [--out FILE] [--lists LIST,...] [--language CODE]`](#data): your own game's names, the reference
  the launcher's docs show as their Game data page.
- `check`, `lint`, `pack [--out FILE]`, `types [--game DIR]`, `dev`, `test [--filter TEXT] [--echo]`, `test --game
  [DIR] [--save NAME] [--window]`, `test --live [--filter TEXT] [--timeout S]`, `add`, `publish [--dry-run]`, `anim`,
  `skeleton --model NAME [--game DIR]`: below; each takes the mod's folder (default: here). `skeleton`'s and `test
  --game`'s game is this one unless given.

`test` with no `--game` runs the mod's tests ([testing](testing.md)) against the fake game inside the game's exe: the
mod in a realm of its own of the game's QuickJS, the engine the game runs it on, its TypeScript and the TypeScript tests
compiled with the game's own compiler, so a test that passes here ran on the same engine as in the game. The tests'
`assert` is mod-tools' (`lib/assert.js`: `node:assert/strict`'s `ok`, `equal`, `notEqual`, `deepEqual`, `notDeepEqual`,
`throws`, `rejects`, `match` and the rest, the same in Node).

`longshot --version [--json]` and `longshot --help` answer too, before anything of the game starts. What `longshot mod`
runs on is listed in [the mod tool's reference](https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/docs/dev/reference/modtool.md).

## What the tools run on your PC

**`check` and `dev` compile the mod's modules and run its `tsc`, and the fake game's `test` runs the mod's code on your
PC, as `npm test` does.** `test` against the fake game runs the mod and its test files in the game's tool (or in Node),
with your rights: the fake game is not a sandbox, and a test file can do anything a program of yours can (read your files, use the network,
start programs). `check` and `dev` link the mod's modules without running them, but run the `tsc` in its
`node_modules`. `test --game` runs the mod and its tests in the game, with the permissions its manifest lists (never an
unsafe one you did not grant: [testing](testing.md#what-a-test-run-grants)). So run them only on mods you trust, as you
would `npm install` and `npm test` on a project you cloned: read a mod's tests and its `package.json` before you run
them on a mod someone else wrote. `lint` and `pack` read the mod's files and run nothing of it; `types` runs a `tsc` as
`check` does, the mod's own first. In the game, a mod runs only with the permissions you granted it.

### The folders a command may touch

Under the game (not in Node), each command reads and writes files only in the folders it needs, set before any of the
mod's code runs:

| Command | Reads and writes | Reads |
|---|---|---|
| `check`, `lint`, `pack`, `types`, `test`, `add`, `publish`, `format` | the mod's folder (the one named, else the one you are in); `pack --out`'s file, `publish --out`'s folder | where the `tsc` and `node` it found are; `types --game`'s, `test --game`'s and `test --live`'s game; `--registry` |
| `dev` | the mod's folder; its copy in the game's `mods/<owner>/<name>/` | the game folder; where `tsc` and `node` are |
| `new` | the new mod's `mods/<owner>/<name>/` | the game folder, the launcher's folder |
| `run` | the game's `dev/` (the Dev profile) and `logs/`; the control bridge's socket folder | the game folder, the player's user folder (the save it copies), the mod's folder |
| `allow` | the game's `dev/` | the game folder, the mod's folder |
| `data` | `--out`'s file | the game folder |
| `where`, `doctor` |  | the game folder, the player's user folder, the launcher's folder, where `node`, `tsc` and `git` are, the mod's folder |
| `anim`, `skeleton` | `--out`'s file | the glTF file; `skeleton`'s game |
| the others (`status`, `log`, `eval`, ...) |  | the game folder, the mod's folder; `eval -f`'s and `sequence`'s file |

Every command also reads the SDK's own files, and has a scratch folder of its own in the system's temp folder
(`os.tmpdir()`), removed at its end. A path outside these, or one that leads outside through `..` or a link, is refused
with an error whose `code` is `ERR_ACCESS_DENIED` (as Node's permission model says it) and whose `reason` says why:
`modtool.fence.outside`, `modtool.fence.dotdot`, `modtool.fence.link` (a link in the path leads outside, as a
`node_modules` linked from elsewhere does) or `modtool.fence.loop`. So a test file, or a mod's code under the fake game,
cannot read your other files or write outside its folder through `fs` by mistake. It is not a sandbox: the programs a command starts
(`tsc`, `zstd`, the game, Python) run with your rights, and a test file, or the mod's code under the fake game, can start one
too (it runs beside the tools, and can reach what they reach). Run `longshot mod` commands only on mods whose code you trust, as
you would `npm test`.

Each takes the mod's folder (with `mod.json`; default: here). The tools' own settings for a mod can go in
`.longshot-mod.json` beside `mod.json`, a dot file that is never packed and that the game does not watch:

```json
{ "game": "../Longshot-runtime", "registry": "../my-registry" }
```

## dev

```sh
longshot mod dev
```

In the mod's folder: watches it (a look at its files' sizes and times every half second), and at each change checks it
as the game would load it: `mod.json`, its modules compiled and linked ([check](#the-tools-longshot-mod)), and its
types when there is a `tsc` (`--no-types` skips them). When it would load, `dev` asks the running game to load it
again, through the control bridge (`mod_reload`); when it would not, it prints why and the game keeps the code it has.
It prints the mod's log lines as the game writes them (the bridge's `mod_log`: its `log.info` lines, its faults, its
reloads). The game is the one `longshot mod run` started; with none answering, `dev` says so and checks each change
meanwhile, and attaches when the game comes.

A mod made by `longshot mod new` lives in the game's `mods/` already, so nothing is copied. A mod kept elsewhere (`dev
--game DIR` in its folder) is copied into the game's `mods/<owner>/<name>/` at each change first: what a package of it
would hold (`mod.json`, `src/`, your assets: the same files as [pack](scripting.md#the-dev-loop)), only the files that
differ, each through a dot file renamed over the old one, so the game never reads half a file. The copy has a
`.longshot-dev` file in it; `dev` replaces only such a folder, or one holding the same mod.

| Option | |
|---|---|
| `--game DIR` | The game's folder (default: this game; from `longshot-mod`, `LONGSHOT_GAME`, else `"game"` in `.longshot-mod.json`) |
| `--once` | One round (the checks, a copy) and stop: for a script, or to put the mod in place before the game starts |
| `--no-types` | Without the type check (no `tsc` needed) |
| `--reload` | Ask for a reload at the first round too, even when nothing changed |
| `--no-log` | Do not print the mod's log lines |

What to know:

- **`mod.json` is read at the game's start only.** When a field a start reads changes (`id`, `entry`, `runtime`,
  `permissions`, `optionalPermissions`, `settings`, `net`, `exports`, `dependencies`, `claims`, `multiplayer`,
  `requires`, `api`) and the mod checks, `dev` asks the game to start again rather than reload (the bridge's
  `mod_restart` with `manifest`, as [`restart --manifest`](#restart)): the game starts with the command and environment
  it was started with, and `dev` attaches to it once it answers. Nothing is to be done by hand.
- **A mod new to the game** is found at its next start (one added while it runs is logged, [hot reload](dev.md)), and
  is off until you turn it on in the Mods tab and grant what it asks for, like any mod found for the first time
  ([Turn a mod off](../../../docs/user/using-mods.md#turn-a-mod-off)).
- The game also reloads a folder mod by itself when its files change ([hot reload](dev.md)); `dev`'s reload comes
  only after the checks pass.

## restart

```sh
longshot mod restart              # the mod of the folder here
longshot mod restart --manifest   # the game itself, to read mod.json again
```

Starts a folder mod again from its entry, in a new runtime (the bridge's `mod_restart`). A reload keeps the values the
mod gave `dev.keep`; a restart does not, so the mod starts as it does at the game's start. A running mod is stopped and
started as the Mods tab's switch off and on does it (`lifecycle.stopping` first), which needs a mod whose switch takes
effect at once: one with files the start serves or a texture pack, or one a mod that has them needs, is refused
(restart the game). A stopped or failed one starts as its page's Start again does. It answers once the mod runs, or once
it waits for the player's answer to its permissions in the game. A package and a system mod are refused.

`--manifest` starts the game itself again instead, with the command and environment it was started with, as the
bridge's `relaunch` does: the game reads `mod.json` at its start alone. `dev` asks for it by itself when `mod.json`
changes in a way a reload does not take ([dev](#dev)).

## eval

```sh
longshot mod eval 'export default 1 + 1'
longshot mod eval 'import * as main from "./src/main.ts"; export default main.counts()'
longshot mod eval -f probe.ts --id local/my-mod --json
```

Runs code in a running mod's own runtime and prints what it gives (the bridge's `mod_eval`). The code is a module,
compiled by the game's compiler (oxc) as a module of the mod's own folder, so its imports resolve as the mod's:
`import * as main from "./src/main.ts"` gets the module the running entry has, with its state. It runs with the mod's
grants and budgets: a call needing a permission the mod lacks throws `PermissionError`, and code that runs past the
time a callback may have is a fault of the mod's, as any of its callbacks would be. A top-level `await` is waited for.

The reply is its default export as JSON (at most 64 KB), the mod's log lines while it ran (printed to the standard
error), and its error with the stack when it threw (exit 1). `--json` prints the whole reply. `--id` names the mod
(default: the `mod.json` of `--mod DIR`, else of the folder here); `--timeout` is in seconds (30).

Eval is refused unless every gate holds, and the refusal names the gate:

1. **Dev mode**: the game was started with `--mod-dev` (`longshot mod run` does).
2. **`HOS_CONTROL_EVAL=1`** in the game's real environment: `longshot mod run --eval` sets it. `longshot_env.txt` can
   never set a `HOS_CONTROL` name, and `run` never takes one from `launch.json`.
3. **A folder mod**: a package (`.lsmod`, `.zip`) is refused.
4. **Not a system mod.**
5. **No permission of the unsafe tier** (`native`, `memory.read`, `memory.write`, `hooks.unsafe`, `exefs`) granted to the mod.
   Those grants live in the trust file.

The mod must also be running. `longshot mod status --json` says whether the game has eval on (`"eval": true`).

## Seeing and driving the game

The control bridge's own commands, on the game `run` started:

| Command | What it does |
|---|---|
| `shot [PATH] [--json]` | A screenshot (PNG) of the next frame: to PATH, else the bridge's `shots/` folder; prints its path and size |
| `press <BUTTONS> [--frames N] [--exclusive]` | Holds buttons (`A`, `A+B`, `ZL+LUP`) for N frames (8) |
| `stick <L\|R> <X> <Y> [--frames N]` | Holds a stick at X, Y (-1 to 1; `stick L 0 1` is forward) for N frames (8) |
| `sequence <FILE> [--units frames\|hos]` | Presses from a file: JSON steps (`[{"buttons": "A", "at": 0, "frames": 8}, ...]`) or `HOS_INPUT_SCRIPT`'s text (`0:A,30:B/12`) |
| `teleport [DESTINATION]` | (OoT) To a destination's index or map; with none, the list of destinations |
| `wait <STATE\|EVENT> [ARG] [--timeout S]` | Until a state (`boot`, `intro`, `menu`, `loading`, `play`) or an event (`in_play`, `loading_start`, `loading_end`, `change`, `map [NAME]`, `frames N`) |
| `raw <JSON> [--timeout S]` | One request of the [bridge's protocol](https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/docs/dev/reference/control-bridge.md) (`'{"cmd": "status"}'`), its reply printed |

None of them can answer the game's permission prompt or accept a mod's code: presses reach the game's controller read,
never its menu, where those are asked. They take the player's own keys, mouse and controller.

## allow

```sh
longshot mod allow local/my-mod
```

For a person at a terminal, with the game closed: turns the mod on in the Dev profile's list (`dev/profile.json` in the
game folder) and grants it the permissions its `mod.json` lists that are neither of the unsafe tier nor a system mod's,
once they type the mod's id back. It refuses with no terminal (a coding agent's tool, a pipe) and while the game runs,
and writes nothing then. It never writes the trust file, never grants an unsafe permission and never accepts a code
mod's code: those stay the game's own questions. A coding agent does not run it; it may tell you that you can.

## lint

```sh
longshot mod lint
```

What the game, the launcher and the portal would say of the mod, without running any of it. `not ok` lines fail it
(exit 1); `warning` and `hint` lines do not.

- **The manifest**, by the rules of the game's reader ([manifest](manifest.md)): every problem at once, each with what
  to change. First among them: a mod with **`state.write`, `items.grant`, `content.add` or `actors.spawn` whose
  `"multiplayer"` is `"local"`, or left out (its default)**, is refused by the game's loader and stays off. A mod that changes the game everyone in a
  room shares cannot be one player's own choice: say `"multiplayer": "all"` (every player needs it) or `"host"`.
  Also the portal's: a `license`, a three-part `version`, an id that is not `longshot/...`.
- **Permissions used against declared.** `lint` follows each `import` of a `longshot/...` module and the members you
  call on what it imports (`player.set(...)`, `flags.get(...)`, `damageTaken.add(...)`, `update.on(...)`, a `Hud`
  mounted from `longshot/ui`, `connect` of `longshot/net`), and looks up the permission each needs in the API's schema.
  One used and not in `permissions` or `optionalPermissions` is an error (the call throws `PermissionError` in the
  game); one declared and never seen used is a warning, since the player is asked for it before the mod starts. It is
  a reading, not a type checker: a binding copied to another name is not followed.
- **Other mods.** An `import ... from "mod:<id>"` of a mod `dependencies` does not name is an error; of an optional one,
  a warning (a static import needs it there: `load()` of `longshot/mods` takes an optional one).
- **The network.** A `wss://` or `https://` address written in the code whose origin is not in `net` is a warning; a
  `ws://` or `http://` one too, since the game reaches only the encrypted ones.
- **The mod's own data** ([JSON modules and `longshot/files`](data-files.md)). An error for a JSON import without
  `with { type: "json" }`, or of a file that is missing, is not JSON or is left out of the package; and for a
  `longshot/files` read or `list` written with a literal path that breaks the path rules, names no file (or folder), is
  over 4 MB, is not UTF-8 (`text`) or not JSON (`json`), or that `pack` leaves out (a file under `test/`: the read
  works in the folder and fails in the package). `exists` and `size` are not checked: a missing file is their answer.
- **The game's own files.** A file in one of the game's formats (by its first bytes: SARC, Yaz0, BNTX, BFRES, BYML,
  MSBT, Zstandard, NSO and more; or by its name) outside `romfs/` is an error: a package carries scripts, typed patches,
  text and assets you made, never the game's files or anything made from them. In `romfs/` it is a warning: the portal
  holds every release with replacement files for a person's approval.
- **Your game's names.** A file [`data`](#data) made (its notice in its first lines), anywhere in the mod's folder,
  packed or not, is an error, and `pack` refuses the folder too: it is made of your game and never leaves your PC.
- **Budget hints** ([the limits](scripting.md)): a package's scripts over 2 MB is an error (the most a mod may bundle);
  code on every frame (`frame`, `useFrame`), an `actors.list()` with no query, and a loop with no end condition are
  hints.

## add

```sh
longshot mod add mooki/item-names
longshot mod add "mooki/item-names >= 2.0" --optional
```

Adds another mod as a dependency. From the registry it takes the newest **published** release (not one waiting for
review, not a withdrawn one) that is for your mod's `api` and fits the version you asked for, then:

- `mod.json`'s `dependencies` gets `mooki/item-names >= <that version>` (or your constraint; `?` with `--optional`,
  `(?)` with `--hidden`), in place of any entry for the same mod. The rest of the file stays as you wrote it;
- `package.json`'s `longshotDependencies` gets `"mooki/item-names": "<version>"`, the version your tools took (npm
  ignores the field; `mod.json` stays what the game reads);
- a library's published declarations (its `mod.d.ts`) go to `types/mooki/item-names.d.ts`, checked against the
  registry's hash, so `import { name } from "mod:mooki/item-names"` is typed; `tsconfig.json`'s `include` gets
  `"types"` when it has an include list without it;
- `longshot-lock.json` records the version, the package's and the declarations' hashes and the registry.

`types/` and `longshot-lock.json` are yours, not the mod's: `pack` leaves them out. Your tests stand the library in with
`game.fakeMod(id, { exports })` ([mods together](mods-together.md)), so `add` never downloads its code.

`longshot mod add system/discord` (one of Longshot's [system mods](system-mods.md#system-mods-as-libraries)) writes only
`mod.json`'s entry (`"system/discord"`, `"? system/discord"` with `--optional`, a version only when you give one): it
comes with Longshot, so nothing is fetched or locked, and its types are `@longshot/api`'s already. In the fake game a mod
that depends on a system mod runs beside this checkout's copy of it (`game/mods/<name>`), as in the game:
`game.systemMod("discord")` is its game, `game.systemMod("discord", { off: true })` the player having switched it off
(`game.addMod(dir, { off: true })` for any mod). `game.switches` are the list's switches (`profile.json`'s `"on"`) the mods start by (a system
mod's `legacySwitch` line of `game.optionsFile` carried in once); a mod whose required dependency is off does not start
(`game.mod(id).notLoaded` says why, and `start()` throws for the test's own mod).

### The registry

Until the portal exists, the registry is **a local index**: `--registry <folder or file>`, else
`LONGSHOT_MOD_REGISTRY`, else `"registry"` in `.longshot-mod.json`. With none, `add` says the portal is not there
yet. An `https://` address is the portal's client, which refuses for now (no network is used).

The index is the one the portal's index repository will publish (spec 15.2), `index.json`:

```json
{ "format": 1,
  "mods": {
    "mooki/item-names": {
      "releases": [
        { "version": "2.1.0", "api": "0.1",
          "package": "packages/mooki.item-names_2.1.0.lsmod", "sha256": "<64 hex digits>", "size": 12345,
          "types": "types/mooki/item-names/2.1.0/mod.d.ts", "typesSha256": "<64 hex digits>",
          "manifest": { "id": "mooki/item-names", "version": "2.1.0", "exports": ["name"] },
          "review": "published" } ] } } }
```

Paths are relative to the index's folder. `review` is `published`, `waiting` (for a person) or `withdrawn`. The
portal's index will be signed; a local one is your own and carries no signature, so none is checked.

## types

```sh
longshot mod types
```

Writes `longshot-env.d.ts` beside `mod.json` from its `requires` and `settings` (`check` and `dev` write it too), so
the types know which features the mod requires and what its settings hold. For a **library** (a mod with `"exports"`
in `mod.json`, [mods together](mods-together.md)) it also writes `mod.d.ts` beside `mod.json`, its published
declarations: each export's signature as the entry module declares it, made async, since a call across mods is. It
needs the mod's `tsc` for that (without one it says so and writes only `longshot-env.d.ts`). Commit `mod.d.ts` and run
`types` again when an export changes (`check` says when the committed one is out of date): `pack` puts it in the
package, `publish` names it in the release record, and the portal publishes it with the release.

`longshot mod types --game DIR` (a dump's folder, its RomFS, or a runtime's) also reads your own game: its actor
components into `longshot-components.d.ts` and `.json` (`content.actor`'s `components` typed, and checked by the fake
game: [Content](content.md#components)), and its behaviour trees' node classes into `longshot-ainb-schema.txt` (what the
fake game checks a tree's [new nodes](behaviour.md#new-nodes) against). They are made of your game's files: never
commit or ship them (`.gitignore` them; `pack` leaves them out).

## data

```sh
longshot mod data                                  # each list and its count
longshot mod data --out ~/my-game-data.json        # the reference itself, outside any mod's folder
```

The names a mod writes are the game's own: the actor to copy (`content.actor({ from: "Enemy_Octorok" })`), the map to
place in, the item to grant (`Item_Bomb`), the flag to watch, the label to change, the model or texture to skin, the
sound to replace. These docs show a few as examples and never list them all: a list of them is made from the game, so
it is never committed or published anywhere. Your own game lists them instead, on your PC: `data` reads the game
folder's `romfs/` (the files the build unpacked from your dump) as the game ships them, without any mod, and writes
nowhere but `--out`. It starts nothing of the game, fetches nothing and logs no name. The launcher runs it for you
(Mods, Making mods: *Generate the game data reference*) and shows the lists as the docs' Game data page, a table with a
filter for each.

| List | Each row | Where a mod uses it |
|---|---|---|
| `actors` | `name`, `category` (its name's first part: `Obj`, `Enemy`, `Npc`...), `displayName` (its name in the language, when it has one), `model` (`<ModelProjectName>.<FmdbName>`) | `content.actor({ from })`, `actors.spawn`, `read.row` |
| `maps` | `name` (as `state().map` and `read.placements` take it), `folder`, `displayName` (its place's name in the language, as `read.mapName` finds it, when it has one), `versions` (`Child`, `Adult`), `files` | `content.place`, `read.placements`, `read.mapName` |
| `items` | `name`, `displayName`, `pouch` (its pouch category) | `items.grant`, `content.item({ from })` |
| `flags` | `name` (`0x` and its hash: the game's list keeps no names), `kind` (`bool`, `int`, `uint`, `enum`, `float`, `string`, or the list's own name), `default`, an enum's `values`, `saved` | the flags a mod reads and watches |
| `songs` | `name`, `kind` (`bgm`: the music the game streams; `ocarina`: the songs Link learns), `displayName`, `file` | `items.grant` (a song), a replaced stream |
| `sounds` | `name`, `file` (the archive or stream that holds it) | a sound a romfs mod replaces |
| `messages` | `file` (in the text archive), `name` (its label), `text` (plain, as `read.text` gives it) | `content.text`, `read.text` |
| `models`, `textures` | `name`, `file` | `content.model`, a skin, `skeleton --model` |
| `tables` | `name` (as `read.row` takes it), `rows`, `file` | `read.row` |

Every list is sorted by name; a list your game has nothing for is empty. `--lists actors,items` makes only those;
`--language` (as `read.text` takes it: `USen`, `en`, `fr-CA`...) picks the texts' language, by default the game's own
(`language.txt`). `--json` prints the JSON; `--out FILE` writes it to FILE whole, or leaves FILE as it was when
something fails (exit 1, the last line says why; 3 when the game folder has no `romfs/`: build it again). Its first
lines (`"data": 1`, the shape's version, then a `"notice"`) say it was made from your game.

**It is yours alone.** The file is made of your copy of the game, like a pack or a frame dump: never commit it, put it
in a mod, attach it to an issue or paste it in a chat ([the rule with no
exceptions](https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/CONTRIBUTING.md#the-rule-with-no-exceptions)).
`pack` and `lint` refuse a mod folder that holds one, wherever it is in the folder; keep it outside (the launcher
keeps its own copy in its cache, deleted with the build).

## anim and skeleton

`longshot mod anim <file.gltf|.glb> [--out FILE] [--fps 30] [--loop] [--name NAME]` writes a glTF's named animations as an animation
file the game reads (the curves only: it ships with the mod), and `longshot mod skeleton --model
<ModelProjectName>.<FmdbName> [--game DIR] [--out FILE]` (default: this game) writes a model of your own game's skeleton as a glTF to animate against (never shipped).
`check` reads the mod's PNGs and glTF files as the game takes them. [Assets](assets.md#animations) has the workflow.

## publish

```sh
longshot mod publish --dry-run
```

Makes a release as the portal will take it (spec 15.3, 15.4), on this PC:

1. `lint`: a release with a problem is not made;
2. `pack`, into `.longshot/publish/<owner>.<name>_<version>.lsmod`;
3. the release record beside it, `<owner>.<name>_<version>.release.json`: the entry the index will hold (version, API,
   package, sha256, size, the files, the manifest, a library's declarations and their hash), and what the portal's
   checks will make of it: the permissions and what changed since the registry's last release, and whether it goes out
   on the automatic checks alone or waits for a person;
4. the upload: **refused**, saying why. The portal and its signing keys do not exist yet (M12).

`--dry-run` stops before the upload and exits 0. `--registry` (as for `add`) lets it check the version against the
registry's last release (a version is published once) and show the permissions' change.

It refuses a release whose id is `local/...` (a published mod's owner is the account that publishes it), one with no
`license`, and an unsafe one (sites, ExeFS patches, code modules) whose licence is not GPL-compatible.

Who approves, as the portal will decide it: a person approves every release with replacement game files (`romfs/` or
`romfs.provide`), every unsafe release, and a release that adds `net:*`, `net.lan` or a permission of medium risk or
more (`state.write`, `items.grant`, `input.write`, `actors.write`, `actors.spawn`, ...) that the last one did not
have. Anything else goes out on the
automatic checks.

## format

```sh
longshot mod format            # each source written formatted
longshot mod format --check    # nothing written: exit 1 naming each file that is not formatted
```

Formats the mod's JavaScript and TypeScript with the game's own formatter, oxc's (the engine of
[oxfmt](https://oxc.rs/docs/guide/usage/formatter), from the project whose compiler runs a mod's TypeScript): every
`.ts`, `.tsx`, `.mts`, `.cts`, `.js`, `.mjs`, `.cjs` and `.jsx` file of its folder, but `node_modules`, `dist`, anything
whose name starts with `.` and the declarations `longshot mod types` makes. JSON is left as it is. Its options are
oxfmt's defaults, 120 wide; a `.oxfmtrc.json` in the mod's folder sets `printWidth`, `useTabs`, `tabWidth`, `semi`,
`singleQuote`, `jsxSingleQuote`, `trailingComma`, `arrowParens` and `bracketSpacing` as oxfmt reads them. A file that
does not parse is named and left alone. It needs no Node: `longshot-mod format` forwards to the game.

## shaders and sites port: Node

`longshot-mod shaders [folder] [--check]` compiles a mod's screen effects, every `.glsl` in its folder, into a
`.glsl.spv` beside each with glslang ([screen effects](gfx.md)), and `longshot-mod sites port` (below) runs a
checkout's Python: both are `longshot-mod`'s, on Node ([from a checkout](#from-a-checkout-longshot-mod-on-node)).
`longshot mod shaders` and `longshot mod sites` say so.

## sites port

```sh
longshot-mod sites port --to ../Longshot/work/sa/image --from ../old-work/sa/image
```

For an **unsafe** mod with its own hook sites (`sites.toml`, spec 8.3): finds each site again in another game build,
from its signature, and says which need a person. `--to` (and `--from`) is the image a lift made of that build on
this PC: `<work>/sa/image` (or the `<work>` folder), from the player's own dump. Nothing is sent anywhere, and nothing
of the game is written but what a site table already holds: names, offsets and masked instruction words.

Per site:

- **found**: its signature is in that build exactly once (or several times, and the site's `builds` names this build's
  place among them), and its guards hold. `--write` puts the function's name into the site's `builds` table for that
  build (`builds = { <build id> = "f_8xxxxxxx" }`), next to the builds it already names;
- **needs a person**: not there, or there several times. With `--from` (a build the site is known in), it offers a
  longer signature where one makes the site unique: the site's words and the ones after them in the old build, up to
  the 16 words a signature may have. Check what it found before you take it.

Exit 0 when every site is found, 1 when some need a person, 2 when it could not run. `--json` prints the results as
JSON.

The search is the lift's own (`nx2/hooks.py`), so a site `sites port` finds is one the build finds: the command runs
`nx2/mod_sites_port.py` of a Longshot checkout with Python 3.11 or newer (`--longshot <folder>`, else `LONGSHOT_DIR`,
else the checkout `@longshot/mod-tools` sits in; `LONGSHOT_PYTHON` names the Python).

**Not yet in this checkout:** `nx2/mod_sites_port.py` and `nx2/hooks.py` belonged to the old Python lift, which the
builder has replaced, and the search has not been ported to it yet: `sites port` stops, saying it could not run (exit 2).

## From a checkout: longshot-mod on Node

The same commands run on Node 22 or later (26 is the one to use: [mise](https://mise.jdx.dev)'s `mise use node@26` in
the mod's folder), as `longshot-mod`, the `bin` of `@longshot/mod-tools` in a Longshot checkout
(`assets/modding/packages/mod-tools`; nothing is on npm: a mod's `package.json` names it as
`"file:../Longshot/modapi/packages/mod-tools"`, [getting started](getting-started.md#without-a-game-or-in-ci-the-tools-from-a-checkout)).
That is where `shaders` and `sites port` run, and how a CI job with no game runs the rest (`test` against the fake
game too: in Node, the same fake game on Node's engine).

`longshot-mod` is a thin wrapper: it hands the game's commands to the game the mod belongs to, that game's own
`longshot mod` (found by `--game` of `dev`, `test` and the game's own commands, `LONGSHOT_GAME`, the mods folder the mod
is in, `.longshot-mod.json`, the launcher's default build), so they run as that game runs them, and warns when that
game's mods API is not the mod's `api`. `where`, `doctor`, `new`, `run`, `attach`, `status`, `reload`, `restart`,
`log`, `eval`, `shot`, `press`, `stick`, `sequence`, `teleport`, `wait`, `raw`, `allow` and `stop` go to the game
whenever one is found. `check`, `lint`, `pack`, `types`, `dev`, `test` (against the fake game, `--game`, `--live`),
`add`, `publish`, `anim` and `skeleton` run in Node instead in a checkout, with `LONGSHOT_MOD_NODE=1`, or with no game
found; `test` against the fake game also when the game found is older than its fake game (its tools have no
`lib/vm.js`). In Node the fake game compiles with `oxc-transform`, the npm build of the game's compiler at the game's version, which `@longshot/mod-tools` depends on;
else the mod's own `node_modules/oxc-transform`, else `LONGSHOT_OXC_TRANSFORM` (a folder that holds
`node_modules/oxc-transform`, or the package's folder itself). The two hosts give the same output, exit codes, files
and package bytes for every example (`tests/test_modtool_parity.py`); only the line naming the compiler differs.

## What a run in the game must still confirm

These commands are checked game-free: `tests/test_mod_tools.py` (the package's own Node tests) and the Rust tests of
the game's `longshot mod` (`cargo test -p script`, `game/crates/script/src/modtool`; `cargo test -p longshot-game`,
its `modtool` and `control_mods`). `sites port` has no check here: the script it runs is not in this checkout (above). In the game, one run should
confirm that `longshot mod dev` in a mod's folder makes the game `longshot mod run` started reload it at each change
(and not at a change that does not link), and start again at a change of `mod.json`'s permissions; that its log lines
reach the terminal; that `longshot mod test` runs each example's tests against the fake game in the game's QuickJS with
the same results as in Node; that `longshot mod test --game` runs the mod's tests in the game's test mode and prints
its results;
and that `restart`, `test --live` and, in a game `run --eval` started, `eval` answer as above.
