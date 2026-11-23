# Your first mod

This tutorial makes a small script mod with nothing but the game: it writes Link's hearts to the log when they change,
shows them on the HUD, and turns them red at a number of hearts the player chooses. On the way it covers the game's own
mod commands, the manifest, the game's reload, tests in the game, a HUD, a setting, and packing the mod to share it. It
takes about half an hour, and needs no Longshot checkout, no Node and nothing installed but the game.

The finished mod is in the game's SDK as `sdk/examples/first-mod` (in the repository,
[`assets/modding/examples/first-mod`](../examples/first-mod)), with its tests: copy it if you would rather start from
the end.

> **The API is a preview (0.x).** Script mods run in the game, but few have been played with yet, and a new minor version
> of the API may change anything here. File mods (textures, models, texts) need none of this:
> [using mods](../../../docs/user/using-mods.md) and [the file mod contract](../../../docs/dev/reference/mods.md) cover them.

**Steps:** [1. What you need](#1-what-you-need) · [2. Make the mod](#2-make-the-mod) ·
[3. The manifest](#3-the-manifest-modjson) · [4. A first script](#4-a-first-script) ·
[5. In the game](#5-run-it-in-the-game) · [6. Tests](#6-test-it-in-the-game) · [7. A HUD](#7-add-a-hud) ·
[8. A setting](#8-add-a-setting) · [9. Lint and pack](#9-lint-and-pack-it) · [Next](#where-to-go-next)

## 1. What you need

- **The game, built by the launcher.** Its folder holds everything a mod needs: the guides (`sdk/docs/`), the API's
  types, the examples, and the `longshot mod` commands, which run inside the game exe. Until
  [#1958](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/1958) is merged, that means a build of it: in the
  launcher, set **Track** to **Pull request**, choose **Find a pull request…**, enter `1958`, and build it.
- **An editor**, any. One that knows TypeScript (VS Code, Zed, a JetBrains IDE) shows the API as you type, from the
  types the mod's folder carries.
- **Optionally, TypeScript 7** (`tsc`), for full type checks: `longshot mod check` uses it when it finds one. It is the
  public npm package `typescript` (`npm i -D typescript@7.0.2` in the mod's folder, or `npm i -g typescript@7.0.2`), so
  it needs Node to install; once installed it is a native program. Nothing else needs it: the game compiles a mod's
  TypeScript itself, and checks no types.

## 2. Make the mod

Open a terminal in the game folder (`longshot mod where`, below, prints it with every other path). The game's
command line is its exe with `mod`:

```sh
./longshot mod new first-mod          # Linux, in the game folder (or bin/longshot mod ...)
.\longshot.exe mod new first-mod      # Windows, in the game folder
```

Below, `longshot mod` means that: `./longshot mod` on Linux, `.\longshot.exe mod` on Windows (the folder's
`longshot.exe` hands it to the game, `bin\longshot.exe`, which you may run as well; a terminal does not wait for it by
itself: [the tools](tools.md) say how). From the mod's own folder
the game is three folders up: `../../../longshot mod check` (`..\..\..\longshot.exe mod check`); or put the game
folder on your PATH. `longshot mod where` says where everything is, and its `exe` line is the exact path to run:

```text
game       /home/you/Games/Longshot/PR 1958 (this game)
version    v0.2-1958..., mods API 0.1
exe        /home/you/Games/Longshot/PR 1958/bin/longshot
sdk        /home/you/Games/Longshot/PR 1958/sdk
docs       /home/you/Games/Longshot/PR 1958/sdk/docs/modding
mods       /home/you/Games/Longshot/PR 1958/mods
...
```

`new` writes the mod in the game's own `mods` folder, where the game finds it:

```text
mods/local/first-mod/
  mod.json                the manifest (step 3)
  src/
    main.ts               the script (step 4)
  test/
    main.test.ts          its tests (step 6)
  tsconfig.json           TypeScript for the game, with the API's types from .longshot/
  .longshot/types/        the API's types and the test API's, copied from the game's SDK
  .longshot-mod.json      which game the mod was made for
  .gitignore
  README.md
  AGENTS.md, CLAUDE.md    the loop and the rules, for a coding agent (agents.md)
```

- **`mod.json`** says what the mod is and what it may do: step 3 goes through it.
- **`src/main.ts`** is what the game runs. There is no `dist/` and nothing to build: the game compiles your TypeScript
  itself as it loads it ([How TypeScript runs](scripting.md#how-typescript-runs)).
- **`test/main.test.ts`** is the mod's tests, run by the game in its test mode (step 6).
- **`tsconfig.json`** sets TypeScript up for the game: the language the game runs (ES2023), ES modules, no DOM and no
  Node, TSX for longshot/ui, and the API's types from `.longshot/types/`, so your editor knows every module, member and
  permission with no npm install. `tsc` only checks (`noEmit`); the game compiles whatever this file says.
- **`AGENTS.md`** is for a coding agent: the loop, and the rules (no game files leave your PC; the agent never answers
  the game's questions for you). [Making mods with a coding agent](agents.md) has more.

Keep the folder under version control (`git init` in it): the launcher renames a build's folder when it updates it,
the mod moves with the build, and `longshot mod where` finds it again. `.gitignore` leaves out what the tools write
(`.longshot/`, `longshot-env.d.ts`, `*.lsmod`).

The rest of this page grows the mod into the tutorial's `first-mod`: change its files as each step says.

## 3. The manifest: `mod.json`

Every mod has a `mod.json`. `new` wrote this one (add `license`, which the portal will want):

```json
{
  "id": "local/first-mod",
  "name": "First Mod",
  "version": "0.1.0",
  "license": "GPL-3.0-or-later",
  "api": "0.1",
  "runtime": "js",
  "entry": "src/main.ts",
  "game": { "builds": ["*"] },
  "permissions": ["state.read"],
  "requires": ["player.state.life", "player.state.maxLife"]
}
```

| Field | What it says |
|---|---|
| `id` | `owner/name`. The owner is `local` until you publish: then it is your account's name |
| `name`, `version`, `license` | What the Mods tab shows. A version has three parts |
| `api` | The API version the mod is written for. While the API is 0.x, a mod written for another minor version stays off, and says so |
| `runtime`, `entry` | `"js"`, and the module that runs first: its source, `src/main.ts`, which the game compiles as it loads it |
| `game.builds` | The game builds the mod works with: `*` for any |
| `permissions` | What the mod needs. `state.read` reads the game ("Can see what happens in your game"); the player is asked for it when they turn the mod on |
| `requires` | Parts of the API the mod cannot run without. On a game build that lacks one, the mod stays off and its line says why. Here: Link's life and its maximum |

Every field is in [the manifest guide](manifest.md), and every permission in [the permission table](permissions.md).

## 4. A first script

`src/main.ts`, as `new` wrote it:

```ts
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

let last: number | null = null;

update.on(() => {
  const p = player.state();
  if (!p) {                // no Link: the title screen, loading
    last = null;
    return;
  }
  if (p.life !== last) {
    log.info(`hearts: ${p.life / 4} / ${p.maxLife / 4}`);   // life is in quarter hearts
    last = p.life;
  }
});
```

What it does:

- **Imports, not globals.** The API is a set of modules: `longshot/game` (the game and its frame), `longshot/player`
  (Link), `longshot/log` and the others ([the module layout](api-guide.md#the-modules)). A mod reaches nothing it does
  not import.
- **The top level runs once**, when the mod starts. That is where you subscribe to events. After that, your code runs
  only in event callbacks, at fixed points of the game's frame.
- **`update`** fires once per game frame, where the game's state is read consistently (it needs `state.read`). `on()`
  returns a subscription; `off()` ends it ([events](api-guide.md#events-are-values)).
- **`player.state()`** is `null` when there is no Link (the title screen, loading): check it. Its values are the game's
  own units, here quarter hearts.
- `p.life` is a `number`, never `null`, because `mod.json` requires `player.state.life`: `longshot mod check` (and `dev`,
  and `types`) writes `longshot-env.d.ts` from `requires`, and the types drop the `null` a game build
  without it would give.

There is nothing to build: the game loads `src/main.ts` and compiles it. Check it (it is optional, and worth it). In the
mod's folder:

```sh
longshot mod check
```

```text
ok - local/first-mod: mod.json, and its entry src/main.ts
using oxc 0.157.0 from the game's own compiler (.../bin/longshot)
ok - the entry module and what it imports compile and link as the game's (oxc 0.157.0)
using typescript 7.0.2 from the mod's node_modules (...)
ok - tsc --noEmit (typescript 7.0.2): no type errors
```

`longshot mod check` reads `mod.json`, compiles the modules with the game's own compiler and links them as the game
does, without running them (so an import of a file that is not there, or of a name a module does not export, fails
here, not in the game), then, with a `tsc` 7 found (the mod's `node_modules`, `LONGSHOT_TSC`, or one on the PATH),
`tsc --noEmit` for the types. Without one it says so and checks the rest: `warning: types not checked: no tsc for the
mod`. Your editor shows the same type errors as you type. The game checks no types: a type error it never sees, it runs.

## 5. Run it in the game

**Start the game for development.** In the mod's folder (or anywhere: it finds the game it is):

```sh
longshot mod run
```

It starts the game in its **Dev profile**: a mods list, trust file and user folder of its own (`dev/` in the game
folder; the first run copies your newest save and your settings into it), so your own list and saves are left as they
are. It also turns dev mode on (`dev.enabled()` is true), the process sandbox, and the control bridge, a private local
socket the next commands talk to the game through ([the Dev profile](agents.md#the-dev-profile)). It waits until the
game answers.

1. Open the menu (<kbd>F1</kbd>), go to the **Mods** tab and select **First Mod**, under Your mods. A mod found for the
   first time is off until you have seen what it asks for.
2. Turn it on. The game asks: "First Mod 0.1.0 asks to: Can see what happens in your game". Choose **Allow**. That
   question, and any other a mod's code or permissions bring, is yours to answer, in the game, with your own keys or
   controller: no command answers it.
3. It starts at once. Load a save.

**Start the loop.** In the mod's folder:

```sh
longshot mod dev
```

`longshot mod dev` watches the mod's folder. At each change it checks it as `check` does (compiled, linked, and the
types with a `tsc`), and when it would load, asks the running game to reload it at once; a change that would not load
is printed, and the game keeps the code it has. It prints the mod's log lines as the game writes them:

```text
local/first-mod: in the game's mods folder (.../mods/local/first-mod)
attached to the game (...): its log lines of the mod follow
watching .../mods/local/first-mod (Ctrl+C to stop)
game:    4120 info  hearts: 3 / 3
```

Now change the script (say, `hearts left: ...`) and save. `dev` checks it and the game compiles and runs the new
code within a frame; the log says `script runtime: local/first-mod: reloading (its files changed)`. A change to
`mod.json` (its permissions, its settings) takes a restart of the game: `dev` says so (`longshot mod stop`, then
`longshot mod run`).

Without `dev`: `longshot mod reload` reloads the mod of the folder you are in, `longshot mod log --follow` prints its
lines, and `longshot mod status` says what every mod is doing. The game also reloads a folder mod by itself when its
files change ([hot reload](dev.md)). `longshot mod stop` closes the game.

**F8** opens the [mod inspector](system-mods.md#the-mod-inspector): what each mod is doing, its time each frame against
its budget, its faults and its last log lines. Its **Reload** reloads the folder mod chosen in its table; <kbd>Shift</kbd>+<kbd>F8</kbd> reloads every folder mod.

## 6. Test it in the game

A mod's tests are `test/*.test.ts` files: each test a function that reaches the state it needs and checks what the mod
did. `longshot mod test --game` runs them in this game, in its test mode: the game starts with no window, loads your
newest save, runs each test as Link plays, prints the results and quits. Nothing is built first: the game compiles
your `src/` and your tests as it loads them. `test/main.test.ts`, as `new` wrote it:

```ts
import type { FakeGame, Tests } from "@longshot/mod-tools";

const hearts = (game: FakeGame): string[] => game.logs.filter((l) => l.text.startsWith("hearts:")).map((l) => l.text);

export default {
  // in both places: Link in play (made up in the fake game), then the mod's line of his hearts
  "logs Link's hearts once he is in play": async (game, assert) => {
    if (!game.isReal)
      game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.waitFor(() => hearts(game).length > 0, 600);
    assert.match(hearts(game)[0], /^hearts: [0-9.]+ \/ [0-9.]+$/);
  },

  // the fake game only: it sets Link's life to what the test wants
  "logs the hearts again when they change": { fake: true, run: async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.frames(3);
    game.setPlayer({ life: 10 });
    await game.frames(3);
    assert.deepEqual(hearts(game), ["hearts: 3 / 3", "hearts: 2.5 / 3"]);
  } },
} satisfies Tests;
```

```sh
longshot mod test --game
```

```text
local/first-mod: tests in the game
1 test file (the game compiles them as it loads them)
starting the game's test mode: .../bin/longshot --mod-tests .../mods/local/first-mod
ok - test/main.test.ts: logs Link's hearts once he is in play
ok - test/main.test.ts: logs the hearts again when they change # skip fake game only
1 passed, 0 failed, 1 skipped (in the game)
```

- A test plays the game for real: it uses your newest save, so use one you can lose (`longshot mod run`'s Dev profile
  has a copy). `--window` shows the run.
- The setup API (`loadSave`, `teleport`, `press`, `waitFor`, `game.logs`, `game.player()`...) is the same in the game
  and in the fake game; what only the fake game can make (a made-up map, Link's life set to a number) says
  `{ fake: true }`. [Testing](testing.md) has every call.
- A test starts with the permissions of `mod.json`; a callback that throws fails the test, with the mod's own stack.

### The fake game (optional, with Node)

The same tests also run against the **fake game**: the API with no game behind it, where a test sets any state and steps
frames, in seconds, on any PC, with no game run. It runs on Node, so it is the one part of this page that needs it: with
Node 22 or later and the mod tools from a Longshot checkout ([at the end](#without-a-game-or-in-ci-the-tools-from-a-checkout)),
`longshot-mod test` in the mod's folder:

```text
local/first-mod: tests against the fake game, API 0.1
ok - test/main.test.ts: logs Link's hearts once he is in play
ok - test/main.test.ts: logs the hearts again when they change
2 passed, 0 failed
```

The fake game runs your mod's code and its tests on your PC, in Node, with your rights, as any project's `npm test`
does: it is not a sandbox. Run it on mods you trust ([what the tools run](tools.md#what-the-tools-run-on-your-pc)).
Every call of the fake game is in [the author's guide](scripting.md#the-fake-game).

## 7. Add a HUD

A mod draws its own UI with components in TSX, from `longshot/ui`: it is shaped like React (function components,
hooks), but it is Longshot's own, and the game draws it. TSX is in a `.tsx` file: rename `src/main.ts` to
`src/main.tsx`, and in `mod.json` say `"entry": "src/main.tsx"`. Add the permission there too:

```json
"permissions": ["state.read", "ui.hud"],
```

and the HUD to `src/main.tsx`, after the `update` listener:

```tsx
import { Hud, Text, mount, useGame } from "longshot/ui";

function Hearts() {
  // read at each `update`; the component renders again only when the value changes
  const hearts = useGame(() => {
    const p = player.state();
    return p ? { life: p.life, maxLife: p.maxLife } : null;
  });
  if (!hearts)
    return <Hud region="top-left" margin={24} />;
  const low = hearts.life <= 4;   // one heart or less
  return (
    <Hud region="top-left" margin={24}>
      <Text color={low ? "danger" : "ink"} weight={low ? "bold" : "regular"}>
        {hearts.life / 4} / {hearts.maxLife / 4} hearts
      </Text>
    </Hud>
  );
}

mount(<Hearts />);
```

- `mount()` shows a surface: a `Hud` is drawn over the game, in one of its regions. Its tree is kept by the game, and
  only what changes is sent, so an idle HUD costs nothing.
- `useGame(selector)` reads the game at each `update` and renders the component again only when what it returns
  changes.
- Colours are the menu's style tokens (`"ink"`, `"danger"`, `"accent"`...), not CSS.

Since `mod.json` changed, restart the game (`longshot mod stop`, `longshot mod run`): it asks for the new permission
("Can draw on your screen over the game") before the mod starts. In the fake game a test can read the UI's tree (a
`{ fake: true }` test: the real game draws it instead):

```ts
"shows the hearts on the HUD": { fake: true, run: async (game, assert) => {
  game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
  await game.frames(1);   // (the HUD shows from the end of the first frame)
  const [hud] = game.ui.hud();
  assert.equal(game.ui.text(hud), "3 / 3 hearts");
  assert.equal(game.ui.find("3 / 3 hearts").props.color, "ink");
} },
```

Windows, lists, buttons, pictures, labels over the world and the mod's own settings page are in [Mods' UI](ui.md).

## 8. Add a setting

The player should choose when the hearts turn red. A mod declares its settings in `mod.json`, and the game draws them on
the mod's page of the Mods tab, with the menu's own rows: there is no menu to write. Add to `mod.json`:

```json
"settings": [
  { "id": "warn_at", "type": "slider", "label": "Warn at", "min": 1, "max": 10, "step": 1, "default": 1,
    "unit": "hearts", "help": "The hearts on the HUD turn red at this many hearts or fewer." }
]
```

and read it in the HUD with `useSetting`, which renders the component again when the player changes it:

```tsx
import { Hud, Text, mount, useGame, useSetting } from "longshot/ui";

function Hearts() {
  const hearts = useGame(() => {
    const p = player.state();
    return p ? { life: p.life, maxLife: p.maxLife } : null;
  });
  const [warnAt] = useSetting("warn_at");   // in hearts
  if (!hearts)
    return <Hud region="top-left" margin={24} />;
  const low = hearts.life <= warnAt * 4;
  // ... as before
}
```

`longshot mod check` (and `dev`, and `types`) writes the setting's type into `longshot-env.d.ts`: `warnAt` is a
`number`, and a misspelt id does not compile. Outside the UI, `get("warn_at")` of `longshot/settings` reads it, and its
`changed` event hears it change. Settings need no permission: they are the mod's own.

Restart the game (`mod.json` changed), then open **First Mod** in the Mods tab: **Warn at** is there, under its switch
and its permissions. In the fake game, `game.setSetting` changes it as the player would:

```ts
"turns red at the hearts the player chose": { fake: true, run: async (game, assert) => {
  game.enterMap("test-field").setPlayer({ life: 8, maxLife: 12 });
  await game.frames(1);
  assert.equal(game.ui.find("2 / 3 hearts").props.color, "ink");
  game.setSetting("warn_at", 2);
  await game.frames(2);
  assert.equal(game.ui.find("2 / 3 hearts").props.color, "danger");
} },
```

Every type of setting (toggles, choices, text, colours, keys), their scopes and how they are kept is in
[Settings](settings.md).

## 9. Lint and pack it

**Lint** says what the game, the launcher and the portal would say of the mod, without running it: the manifest by the
game's own rules, the permissions the code uses against those `mod.json` declares, imports of other mods, and any of
the game's own files in the mod.

```sh
longshot mod lint
```

```text
ok - mod.json: read as the game reads it (local/first-mod 0.1.0)
ok - the permissions the code uses are declared (state.read, ui.hud)
hint: mod.json: the owner "local" is for mods never published: the portal takes a release under your own account's name
lint: no problems
```

A permission the code uses and `mod.json` does not declare is an error (the call would throw `PermissionError` in the
game); one declared and never used is a warning, since the player is asked for it.

**Pack** makes the one file players install:

```sh
longshot mod pack
```

```text
local/first-mod: packed 3 files into .../mods/local/first-mod/local.first-mod_0.1.0.lsmod
```

`longshot mod pack` zips `mod.json`, `src/` (what the game compiles and runs) and your other files (pictures, sounds, a
README, a LICENSE), checked against the game's archive rules; tests and the tools' files (`tsconfig.json`,
`.longshot/`, `node_modules/`) stay out. Its bytes are the same whoever packs the same files. A player copies the
`.lsmod` into their `mods` folder ([installing mods](../../../docs/user/using-mods.md#by-hand-the-mods-folder)).

**Publishing** waits for the mod portal, which is not built yet. `longshot mod publish --dry-run` already lints, packs
and writes the release record the portal will take ([the tools](tools.md#publish)). Before you publish, change the
`local` owner in the id to your own name.

## Without TypeScript

Mods are written in TypeScript, but a mod can also be plain JavaScript: `mod.json`, a `main.js` beside it
(`"entry": "main.js"`) and tests in `test/*.test.js`. The game, `longshot mod test --game` and
`longshot mod pack` take the folder as it is. [The author's guide](scripting.md#plain-javascript) says how.

## Without a game, or in CI: the tools from a checkout

The same commands also run on Node, from a Longshot checkout: for the fake game's tests, for a CI job with no game, or
to work on the tools. Nothing of it is on npm: don't install anything named `@longshot/...` from the public registry,
where nobody owns that scope.

1. Node 22 or later (26 is the one Longshot's own mods use): install [mise](https://mise.jdx.dev), then
   `mise use node@26` in the mod's folder; or any Node 22 or later.
2. A checkout beside your mods: `git clone https://git.magicbean.dev/MagicBeanDev/Longshot.git`.
3. A `package.json` in the mod's folder that points at it, then `npm install` (it brings `tsc` and `oxc-transform`, the
   npm build of the game's compiler, which the fake game compiles with):

   ```json
   {
     "name": "first-mod",
     "private": true,
     "type": "module",
     "scripts": { "check": "longshot-mod check", "test": "longshot-mod test", "lint": "longshot-mod lint",
                  "pack": "longshot-mod pack" },
     "devDependencies": {
       "@longshot/api": "file:../Longshot/modapi/packages/api",
       "@longshot/mod-tools": "file:../Longshot/modapi/packages/mod-tools",
       "typescript": "7.0.2"
     }
   }
   ```

   With `@longshot/api` installed, `tsconfig.json`'s `"types"` can name it (`["@longshot/api"]`) and `"paths"` and
   `.longshot/types/` can go, as the examples' do.

`npx longshot-mod <command>` then takes the same commands as `longshot mod`, and `test` against the fake game.
With a game found (`--game`, `LONGSHOT_GAME`, the mods folder the mod is in, `.longshot-mod.json`, the launcher's
default build) it hands each command to that game's own `longshot mod`, and says when that game's mods API is not the
mod's `api`; in a checkout, or with `LONGSHOT_MOD_NODE=1`, it runs them in Node ([the tools](tools.md)).

## Where to go next

- [Using the Longshot API](api-guide.md): the modules, and the ideas they share (events, handles, features, filters,
  data rules, claims, the frame's order, budgets, permissions, multiplayer).
- [The example mods](examples.md): forty-one small mods with their tests, from a speedrun timer to a photo mode, a
  chest randomizer and a WebSocket client.
- The guides: [Mods' UI](ui.md), [Settings](settings.md), [Storage](storage.md) (a mod's own data, per save),
  [Input](input.md), [Camera](camera.md), [Actors](actors.md), [Rules](rules.md), [Content](content.md),
  [Audio](audio.md), [World drawing](world.md), [the network](net.md) and [the tools](tools.md).
- [The reference](reference.md): every module, function, event and type.
