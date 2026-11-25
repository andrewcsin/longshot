# Making mods with a coding agent

A coding agent (Claude Code, Codex, any agent that runs commands) can make a Longshot mod with you from nothing but your
game folder: no Longshot checkout, no Python. The game itself is the tool. Its folder holds the guides, the API's
types, the examples and the commands the agent runs, and the game it starts can be driven over a local socket: reload or
restart a mod, read its log, see its state, run its tests and code in it, take a screenshot, press buttons.

This page is for you and for the agent. Tell the agent "I want to make a mod for Longshot: read
`<game folder>/sdk/docs/modding/agents.md`", and it has what it needs.

## The game's command line

The game exe answers `longshot mod <command>`. It is `bin/longshot` in a game folder the launcher built (on Linux
`./longshot mod ...` in the folder works too); on Windows, `bin\longshot.exe`, or `longshot.exe` in the game folder,
which hands the command to it and waits. `longshot mod where` prints its exact path as `exe`. Every command below is the game's own: no Node, npm or checkout.

| Command | What it does |
|---|---|
| `longshot mod where [--json]` | Where the game, its mods, saves, logs, SDK and Dev profile are, and whether it runs |
| `longshot mod doctor` | What is there and what is missing, each with what to do |
| `longshot mod new <name> [--owner NAME]` | A new mod in the game's `mods/<owner>/<name>/` |
| `longshot mod run [--eval]` | The game in its Dev profile, in dev mode, with the control bridge on (`--eval`: and `eval` allowed) |
| `longshot mod status [--json]` | The running game and its mods: their state, faults, a question that waits; whether eval is on |
| `longshot mod reload [id]` | Load a folder mod again (the game also does it by itself when a file changes) |
| `longshot mod restart [id] [--manifest]` | Start a folder mod again from its entry, in a new runtime; `--manifest`: start the game again, to read `mod.json` |
| `longshot mod log [id] [--follow]` | A mod's last log lines and faults, then the new ones |
| `longshot mod eval <code> \| -f FILE` | Run code in the running mod's own runtime, with its grants: its default export as JSON, its log lines, its error ([eval](tools.md#eval)) |
| `longshot mod shot [PATH]` | A screenshot of the next frame, as a PNG |
| `longshot mod press`, `stick`, `sequence`, `teleport`, `wait`, `raw` | Buttons and sticks held, a list of presses, a teleport, a wait for a state or an event, any bridge request ([the tools](tools.md#seeing-and-driving-the-game)) |
| `longshot mod stop` | Close the running game |
| `longshot mod check` | The mod as the game would load it: `mod.json`, its modules compiled with the game's compiler and linked, and its types when a `tsc` 7 is found |
| `longshot mod lint` | The manifest's rules, and the permissions the code uses against those it declares |
| `longshot mod dev` | Watch the mod: each change checked, then the running game asked to reload it; its log lines as they come |
| `longshot mod test --game` | The mod's tests in the game's test mode (the newest save, no window) |
| `longshot mod test --live [--filter TEXT]` | The mod's tests in the running game, which goes on running |
| `longshot mod pack` | The `.lsmod` a player installs |
| `longshot mod types`, `add`, `publish --dry-run`, `anim`, `skeleton` | [The tools](tools.md) |

`longshot --version --json` says which Longshot it is. Every command prints plain text, and `--json` where it says so,
to its standard output, so an agent reads it as it reads any tool's; on Windows the game sends it where the caller
points it (a pipe or a file), else to the console it was started from. It is a windowed program there: read it through
a pipe (a tool's call does), and the caller waits for its exit code; typed in cmd or PowerShell, see [the
tools](tools.md) for how to wait.

## What is in the game folder

`longshot mod where` prints these paths:

- `sdk/docs/modding/`: these guides. Start with [getting-started.md](getting-started.md), [scripting.md](scripting.md)
  and [the API guide](api-guide.md).
- `sdk/types/longshot.d.ts`: the API, every module and member, with the permission each needs.
- `sdk/examples/`: forty-one small mods with their tests ([the list](examples.md)).
- `sdk/tools/`: the mod tools `longshot mod` runs.
- `mods/`: your mods, each in `mods/<owner>/<name>/`. A mod is made and changed there, in the game's own folder.
- `logs/longshot_log.txt`: the game's log.

## The loop

1. `longshot mod new my-mod` writes `mods/local/my-mod/`: `mod.json`, `src/main.ts` (it logs Link's hearts), a test,
   `tsconfig.json` with the SDK's types in `.longshot/types/` (no npm needed), and `AGENTS.md` with this loop and its
   rules for the agent (`CLAUDE.md` points at it).
2. `longshot mod check` and `longshot mod lint` after each change: what would stop the game loading the mod, and the
   permissions it uses. With a `tsc` 7 (`npm i -D typescript@7.0.2` in the mod's folder, `LONGSHOT_TSC`, or one on the
   PATH) `check` checks the types too; without, it says so.
3. `longshot mod run` starts the game. The game asks you to turn the new mod on and to accept its code: you answer it,
   in the game.
4. `longshot mod dev` in the mod's folder: the agent changes `src/`, and each change is checked and the running game
   reloads it; the mod's log lines and faults print as they come. A change of `mod.json` that a reload does not take
   (its permissions, settings, entry, ...) starts the game again by itself. Without `dev`, `longshot mod reload` and
   `longshot mod log --follow`; `longshot mod restart` starts the mod from its entry with nothing kept;
   `longshot mod status` says the state of every mod.
5. Seeing it: `longshot mod shot` takes a screenshot to look at; `press`, `stick`, `sequence`, `teleport` and `wait`
   drive the game to the place a change shows. With eval on (below), `longshot mod eval` reads the running mod's state:
   `longshot mod eval 'import * as main from "./src/main.ts"; export default Object.keys(main)'`.
6. Tests: `longshot mod test --live` runs the mod's `test/` in the running game, which goes on;
   `longshot mod test --game` runs them in the game's test mode, a start of their own ([testing](testing.md)). The fake
   game (`longshot-mod test`: seconds, no game run) needs Node and a Longshot checkout's tools, and is optional.
7. `longshot mod pack` for the `.lsmod`; `longshot mod stop` when you are done.

Keep the mod's folder under version control (`git init` in it). The launcher gives a build's folder a new name when it
updates it; the mod moves with the build, and `longshot mod where` finds it again.

## The Dev profile

`longshot mod run` never touches your own mods list or your saves. It starts the game with:

- its own profile, the folder `dev/` in the game folder: its list (`dev/profile.json`), its trust file
  (`dev/trust.json`) and its user folder (`dev/user/`, which the first run fills with a copy of your newest save and
  your settings);
- each folder in the game folder's `mods/` as a development mod (`LONGSHOT_DEV_MODS`): loaded beside the profile's
  mods, on, never written into its list;
- dev mode (`--mod-dev`): `dev.enabled()` is true ([hot reload and dev mode](dev.md));
- the process sandbox on (`HOS_SANDBOX=1`), as for any player with script mods;
- the control bridge on a socket (a named pipe on Windows) only your user can open, named after the game folder;
- the switches the launcher starts the game with, when it wrote them to the game folder's `launch.json`.

## What stays yours

Some things only you do, in the game, with your own keys, mouse or controller:

- turning a mod on, and accepting a mod's code when it is new or changed;
- granting a permission the mod asks for.

No command and no agent can answer those questions for you: the control bridge's presses (`longshot mod press`,
`stick`, `sequence`) reach the game's controller, never the game's menu where they are asked. The tools never write
your own profile's `profile.json` or any trust file. The one command that turns a mod on or grants it anything in the Dev profile's
list, `longshot mod allow <id>`, is yours: at a terminal, with the game closed, it turns the mod on there and grants
its safe permissions once you type its id back, and it refuses an agent's tool ([allow](tools.md#allow)). An agent
following `AGENTS.md` tells you before a question will come, asks before it adds a permission, never adds an unsafe one
(`native`, `memory.read`, `memory.write`, `hooks.unsafe`, `exefs`) unless you ask for it by name ([permissions](permissions.md),
[unsafe mods](unsafe.md)), and never runs `allow`.

**Nothing of the game leaves your PC**: no dump, model, texture, sound or text of the game in the mod, its history or
anything posted. Tests use made-up map names.

## Eval

`longshot mod eval` runs code in the running mod's own runtime, with its grants and budgets, and prints its default
export: the quickest way for an agent to see what a mod holds. Turning it on is yours too: start the game with
`longshot mod run --eval`. It works only when every gate holds, and the refusal names the one that did not
([eval](tools.md#eval)): the game in dev mode (`--mod-dev`), with `HOS_CONTROL_EVAL=1` in its environment (`run
--eval` sets it; `longshot_env.txt` cannot), for a folder mod of the game's `mods` folder, not a system mod, granted no
permission of the unsafe tier, and running.

So an agent uses eval only when you started the game with `run --eval`. It never asks you to grant an unsafe
permission, or to take one away, to get eval; without eval it reads the mod's log, `status` and screenshots instead.

## On Node only

The tests against the fake game, `shaders` and `sites port` run on Node only, with `longshot-mod` (the npm package's
wrapper of these tools, from a Longshot checkout). `longshot mod` says so when asked for them. The control
bridge's whole protocol is in
[its reference](https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/docs/dev/reference/control-bridge.md)
(`longshot mod raw` sends any of its requests).
