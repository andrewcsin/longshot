# Making mods with a coding agent

A coding agent (Claude Code, Codex, any agent that runs commands) can make a Longshot mod with you from nothing but your
game folder: no Longshot checkout, no Python. The game itself is the tool. Its folder holds the guides, the API's
types, the examples and the commands the agent runs, and the game it starts can be driven over a local socket: reload a
mod, read its log, see its state.

This page is for you and for the agent. Tell the agent "I want to make a mod for Longshot: read
`<game folder>/sdk/docs/modding/agents.md`", and it has what it needs.

## The game's command line

The game exe answers `longshot mod <command>`. It is `bin/longshot` in a game folder the launcher built (on Linux
`./longshot mod ...` in the folder works too); on Windows, `longshot.exe` in the game folder. `longshot mod where`
prints its exact path as `exe`. Every command below is the game's own: no Node, npm or checkout.

| Command | What it does |
|---|---|
| `longshot mod where [--json]` | Where the game, its mods, saves, logs, SDK and Dev profile are, and whether it runs |
| `longshot mod doctor` | What is there and what is missing, each with what to do |
| `longshot mod new <name> [--owner NAME]` | A new mod in the game's `mods/<owner>/<name>/` |
| `longshot mod run` | The game in its Dev profile, in dev mode, with the control bridge on |
| `longshot mod status [--json]` | The running game and its mods: their state, faults, a question that waits |
| `longshot mod reload [id]` | Load a folder mod again (the game also does it by itself when a file changes) |
| `longshot mod log [id] [--follow]` | A mod's last log lines and faults, then the new ones |
| `longshot mod stop` | Close the running game |
| `longshot mod check` | The mod as the game would load it: `mod.json`, its modules compiled with the game's compiler and linked, and its types when a `tsc` 7 is found |
| `longshot mod lint` | The manifest's rules, and the permissions the code uses against those it declares |
| `longshot mod dev` | Watch the mod: each change checked, then the running game asked to reload it; its log lines as they come |
| `longshot mod test --game` | The mod's tests in the game's test mode (the newest save, no window) |
| `longshot mod pack` | The `.lsmod` a player installs |
| `longshot mod types`, `add`, `publish --dry-run`, `anim`, `skeleton` | [The tools](tools.md) |

`longshot --version --json` says which Longshot it is. Every command prints plain text, and `--json` where it says so,
to its standard output, so an agent reads it as it reads any tool's; on Windows the game sends it where the caller
points it (a pipe or a file), else to the console it was started from.

## What is in the game folder

`longshot mod where` prints these paths:

- `sdk/docs/modding/`: these guides. Start with [getting-started.md](getting-started.md), [scripting.md](scripting.md)
  and [the API guide](api-guide.md).
- `sdk/types/longshot.d.ts`: the API, every module and member, with the permission each needs.
- `sdk/examples/`: forty small mods with their tests ([the list](examples.md)).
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
   reloads it; the mod's log lines and faults print as they come. Without it, `longshot mod reload` and
   `longshot mod log --follow`; `longshot mod status` says the state of every mod.
5. Tests: `longshot mod test --game` runs the mod's `test/` in the game ([testing](testing.md)). The fake game
   (`longshot-mod test`: seconds, no game run) needs Node and a Longshot checkout's tools, and is optional.
6. `longshot mod pack` for the `.lsmod`; `longshot mod stop` when you are done.

Keep the mod's folder under version control (`git init` in it). The launcher gives a build's folder a new name when it
updates it; the mod moves with the build, and `longshot mod where` finds it again.

## The Dev profile

`longshot mod run` never touches your own mods list or your saves. It starts the game with:

- its own mods list and trust file, `dev/mods.json` and `dev/mods-trust.json` in the game folder;
- its own user folder, `dev/user/`, which the first run fills with a copy of your newest save and your settings;
- dev mode (`--mod-dev`): `dev.enabled()` is true ([hot reload and dev mode](dev.md));
- the process sandbox on (`HOS_SANDBOX=1`), as for any player with script mods;
- the control bridge on a socket (a named pipe on Windows) only your user can open, named after the game folder;
- the switches the launcher starts the game with, when it wrote them to the game folder's `launch.json`.

## What stays yours

Some things only you do, in the game, with your own keys, mouse or controller:

- turning a mod on, and accepting a mod's code when it is new or changed;
- granting a permission the mod asks for.

No command and no agent can answer those questions for you: the control bridge's presses reach the game's controller,
never the game's menu where they are asked. The tools never write `mods.json` or `mods-trust.json`. An agent following
`AGENTS.md` tells you before a question will come, asks before it adds a permission, and never adds an unsafe one
(`native`, `memory.read`, `memory.write`, `hooks.unsafe`) unless you ask for it by name ([permissions](permissions.md),
[unsafe mods](unsafe.md)).

**Nothing of the game leaves your PC**: no dump, model, texture, sound or text of the game in the mod, its history or
anything posted. Tests use made-up map names.

## Not here yet

- On Node only (`longshot-mod`, from a Longshot checkout): the tests against the fake game, `shaders` and `sites port`.
  `longshot mod` says so when asked for them.
- Running a line of JavaScript in a running mod, pressing buttons and taking a picture from `longshot mod` come later;
  the [control bridge](https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/docs/dev/reference/control-bridge.md)
  already presses buttons and takes pictures for test scripts.
