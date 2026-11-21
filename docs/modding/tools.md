# The tools: dev, lint, add, types, anim, publish and sites port

`longshot-mod` (in `@longshot/mod-tools`) has the commands of the [author's guide](scripting.md#the-dev-loop) (`test`,
`check`, `pack`, `shaders`) and those below: `dev`, `lint`, `add`, `publish` and `sites port`, which take a mod from
your editor into the game and out to players, and [`types`](#types), [`anim` and `skeleton`](#anim-and-skeleton). `longshot-mod --help` lists every command and its options.
None of them sends anything anywhere: the mod portal does not exist yet (it is milestone M12 of the
[plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan)), and where a command will need it, it
says so and stops.

They run on Node 22 or later; Node 26 is the one to use. Install [mise](https://mise.jdx.dev), then in the mod's folder
run `mise use node@26`: it writes the mod's `mise.toml`, and mise puts that Node on the PATH there. Any Node 22 or later
works too, from anywhere. TypeScript 7 comes per mod through npm (`"typescript": "7.0.2"` in `package.json`, then `npm install`),
not through mise. It is the type checker only: `check` and `dev` find the mod's `tsc` in its `node_modules`, else at
`LONGSHOT_TSC`, else on the PATH ([checking types](scripting.md#checking-types)). Nothing is built: the game compiles a
mod's TypeScript itself, and `test` and `dev` need no `tsc`. The fake game compiles with `oxc-transform`, the npm build
of the game's compiler at the game's version, which `@longshot/mod-tools` depends on; else the mod's own
`node_modules/oxc-transform`, else `LONGSHOT_OXC_TRANSFORM` (a folder that holds `node_modules/oxc-transform`, or the
package's folder itself). Neither is ever taken from a `node_modules` in a folder above the mod's, and `test`, `check`
and `dev` print which they took and where it is: `using oxc-transform 0.157.0 from @longshot/mod-tools' own dependency
(...)`, `using typescript 7.0.2 from the mod's node_modules (...)`.

## The game's own commands: `longshot mod`

The game exe has a command line of its own for the work that needs the game: `longshot mod <command>`
(`bin/longshot` in the game folder, `bin\longshot.exe` on Windows; `./longshot mod` in a Linux game folder too). It
runs mod-tools' JavaScript inside the game, from the folder's `sdk/tools/`, so it needs no Node, Python or checkout:

- `where [--json]`: the game folder, its version and mods API, the SDK (`sdk/`: these docs, the types, the examples),
  `mods/`, the player's user folder, the Dev profile, the logs, the running game and the tools found.
- `doctor`: the same as checks, each with what to do.
- `new <name> [--owner NAME] [--title TEXT]`: a mod in `mods/<owner>/<name>/` (owner `local` unless given): `mod.json`,
  `src/main.ts`, a test, `tsconfig.json` with the SDK's types copied into `.longshot/types/`, `.longshot-mod.json`
  naming the game, `.gitignore`, a README, and `AGENTS.md` (with `CLAUDE.md`) for [a coding agent](agents.md).
- `run [--no-seed] [--wait SECONDS]`: the game in its Dev profile: its own list and trust file (`dev/mods.json`,
  `dev/mods-trust.json`), its own user folder (`dev/user/`, seeded once with a copy of the player's newest save and
  settings), dev mode (`--mod-dev`), `HOS_SANDBOX=1`, the control bridge on a private socket, and the switches of the
  launcher's start from the game folder's `launch.json`. It waits until the game answers.
- `attach`, `status [--json]`: the game `run` started, its mods' state and faults, a question that waits for the player.
- `reload [id]`, `log [id] [--follow] [--lines N]`, `stop`: a folder mod loaded again, its last lines and then the new
  ones, the game closed. `id` defaults to the `mod.json` of the folder here.

`longshot-mod` (the npm package) forwards these commands to the game the mod belongs to (`--game`, `LONGSHOT_GAME`, the
mods folder the mod is in, `.longshot-mod.json`, the launcher's default build); without such a game, in a checkout, it
runs them in Node. `longshot --version [--json]` and `longshot --help` answer too, before anything of the game starts.
What `longshot mod` runs on is listed in [the mod tool's reference](https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/docs/dev/reference/modtool.md).

## What the tools run on your PC

**`longshot-mod test`, `check` and `dev` run the mod's code on your PC, as `npm test` does.** `test` runs the mod and
its test files in Node, with your rights: the fake game is not a sandbox, and a test file can do anything a program of
yours can (read your files, use the network, start programs). `check` and `dev` compile the mod's modules and run the
`tsc` in its `node_modules`, and `dev` copies the mod into your game. So run them only on mods you trust, as you would
`npm install` and `npm test` on a project you cloned: read a mod's tests and its `package.json` before you run them on
a mod someone else wrote. `lint` and `pack` read the mod's files and run nothing of it; `types` runs a `tsc` as
`check` does, the mod's own first. In the game, a mod runs only with the permissions you granted it; these commands are not the game.

Each takes the mod's folder (with `mod.json`; default: here). The tools' own settings for a mod can go in
`.longshot-mod.json` beside `mod.json`, a dot file that is never packed and that the game does not watch:

```json
{ "game": "../Longshot-runtime", "registry": "../my-registry" }
```

## dev

```sh
longshot-mod dev --game /path/to/the/game/folder
```

Watches the mod's folder; at each change it checks its types (`tsc --noEmit`, with the mod's `tsc`), and copies what a
package of the mod would hold (`mod.json`, `src/`, your assets: the same files as
[pack](scripting.md#the-dev-loop)) into the game's `mods` folder, as `mods/<owner>/<name>/`. The game reloads the
mod by itself ([hot reload](dev.md), dev mode or not; `HOS_MODS_DEV=1` adds the overlay): it watches the mods folder
and reloads a folder mod once its files have been still for 0.3 s, so the copy is the signal. A module that does not
compile, or a type error, is printed, and nothing is copied until it is fixed (`--no-types` copies with type errors).
Lines of the game's log that name the mod (`logs/longshot_log.txt`:
its `log.info` lines, its faults, its reloads) are printed as they come.

| Option | |
|---|---|
| `--game DIR` | The game's folder (a runtime, with `longshot_version.txt`); the copy goes into its `mods` folder. Else `LONGSHOT_GAME`, else `"game"` in `.longshot-mod.json` |
| `--mods DIR` | The mods folder itself, for a game started with `HOS_MODS=<dir>` |
| `--once` | One round (types, copy) and stop: for a script, or to put the mod in place before the game starts |
| `--no-types` | Copy without the type check (no `tsc` needed) |
| `--reload` | With `--once`: when nothing changed, touch the copy's `mod.json`, so the game reloads the mod anyway |
| `--no-log` | Do not print the game's log lines |

What to know:

- **Only what changed is written**, each file through a dot file renamed over the old one, so the game never reads half
  a file; files gone from the mod are removed from the copy. A round that changes nothing copies nothing and the game
  does not reload. The game compiles the changed module again at the reload.
- **`mod.json` is read at the game's start only.** When its permissions, settings, entry, exports, dependencies or
  other fields a start reads change, `dev` says that the change takes a restart of the game; a reload runs the new code
  with the old manifest.
- **A mod new to the game** is found while the game runs (or at its next start), and is off until you turn it on in the
  Mods tab and grant what it asks for, like any mod found for the first time. A script mod then starts at once when the
  game runs confined, which it does when a script mod was on as it started; else it waits for a restart
  ([Changes while you play](../user/using-mods.md#changes-while-you-play)).
- The copy has a `.longshot-dev` file in it. `dev` replaces only such a folder, or one holding the same mod; a folder
  of another mod, or of files that are no mod, at that place is left alone and named.
- The folder copy wins over a packed `.lsmod` of the same id in the mods folder, which is what development wants.
- Not there yet: the control bridge's `mod.reload` and `mod.eval` (spec 13), so `dev` cannot ask a running game to
  reload; it relies on the game's watch of the mods folder.

## lint

```sh
longshot-mod lint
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
- **Budget hints** ([the limits](scripting.md)): a package's scripts over 2 MB is an error (the most a mod may bundle);
  code on every frame (`frame`, `useFrame`), an `actors.list()` with no query, and a loop with no end condition are
  hints.

## add

```sh
longshot-mod add mooki/item-names
longshot-mod add "mooki/item-names >= 2.0" --optional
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

`longshot-mod add system/discord` (one of Longshot's [system mods](system-mods.md#system-mods-as-libraries)) writes only
`mod.json`'s entry (`"system/discord"`, `"? system/discord"` with `--optional`, a version only when you give one): it
comes with Longshot, so nothing is fetched or locked, and its types are `@longshot/api`'s already. In the fake game a mod
that depends on a system mod runs beside this checkout's copy of it (`modapi/system/<name>`), as in the game:
`game.systemMod("discord")` is its game, `game.systemMod("discord", { off: true })` the player having switched it off
(`game.addMod(dir, { off: true })` for any mod). `game.switches` are `mods.json`'s switches the mods start by (a system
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
longshot-mod types
```

Writes `longshot-env.d.ts` beside `mod.json` from its `requires` and `settings` (`check` and `dev` write it too), so
the types know which features the mod requires and what its settings hold. For a **library** (a mod with `"exports"`
in `mod.json`, [mods together](mods-together.md)) it also writes `mod.d.ts` beside `mod.json`, its published
declarations: each export's signature as the entry module declares it, made async, since a call across mods is. It
needs the mod's `tsc` for that (without one it says so and writes only `longshot-env.d.ts`). Commit `mod.d.ts` and run
`types` again when an export changes (`check` says when the committed one is out of date): `pack` puts it in the
package, `publish` names it in the release record, and the portal publishes it with the release.

`longshot-mod types --game DIR` (a dump's folder, its RomFS, or a runtime's) also reads your own game: its actor
components into `longshot-components.d.ts` and `.json` (`content.actor`'s `components` typed, and checked by the fake
game: [Content](content.md#components)), and its behaviour trees' node classes into `longshot-ainb-schema.txt` (what the
fake game checks a tree's [new nodes](behaviour.md#new-nodes) against). They are made of your game's files: never
commit or ship them (`.gitignore` them; `pack` leaves them out).

## anim and skeleton

`longshot-mod anim <file.gltf|.glb> [--out FILE] [--fps 30] [--loop] [--name NAME]` writes a glTF's named animations as an animation
file the game reads (the curves only: it ships with the mod), and `longshot-mod skeleton --game DIR --model
<ModelProjectName>.<FmdbName> [--out FILE]` writes a model of your own game's skeleton as a glTF to animate against (never shipped).
`check` reads the mod's PNGs and glTF files as the game takes them. [Assets](assets.md#animations) has the workflow.

## publish

```sh
longshot-mod publish --dry-run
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
  build (`builds = { <build id> = "f_80b1e140" }`), next to the builds it already names;
- **needs a person**: not there, or there several times. With `--from` (a build the site is known in), it offers a
  longer signature where one makes the site unique: the site's words and the ones after them in the old build, up to
  the 16 words a signature may have. Check what it found before you take it.

Exit 0 when every site is found, 1 when some need a person, 2 when it could not run. `--json` prints the results as
JSON.

The search is the lift's own (`nx2/hooks.py`), so a site `sites port` finds is one the build finds: the command runs
`nx2/mod_sites_port.py` of a Longshot checkout with Python 3.11 or newer (`--longshot <folder>`, else `LONGSHOT_DIR`,
else the checkout `@longshot/mod-tools` sits in; `LONGSHOT_PYTHON` names the Python).

## What a run in the game must still confirm

These commands are checked game-free (`tests/test_mod_tools.py`, `tests/test_mod_sites_port.py`). In the game, one run
should confirm that a mod `longshot-mod dev --game <runtime>` copies is reloaded by the running game (hot reload is on
by default) when a source changes, once per copy, that the game compiles the changed module again, and that its log
lines reach the terminal.
