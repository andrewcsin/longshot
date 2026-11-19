# Scripting mods: the author's guide

> **Preview, API 0.x: runs in the game, not yet played.** The game loads script mods now: each in its own QuickJS-ng
> interpreter, with the budgets below, its `frame` and `update` events at the frame's serial point, and the log.
> `game.state()`, `game.flags` and `player.state()` read the game's own services
> ([Modding API Plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan), milestone M3), but not
> every field yet: `game.state.timeOfDay`, `player.state.velocity` and `player.state.maxRupees` are absent in the game
> for now (`has()` says false, a mod that `requires` one stays off, the field reads `null`), and `map` is the game's
> own name of the map until Longshot's name list exists. The permission prompt is not drawn yet
> ([granting by hand](#running-it-in-the-game) until it is); and nothing here has been played with real mods yet.
> While the API is 0.x, a new minor version may change or remove anything here.
> Mods that replace the game's files work today: see [Using mods](../using-mods.md).

<!-- generated:version -->
This guide describes API **0.1** (schema sha256 `46056f4d3942a325`).
<!-- /generated:version -->
The tables marked *from the schema* below are written by the API's generator, as are the [reference](reference.md)
and the [permission table](permissions.md), so they always say what the API really has.

**Contents:** [What a script mod is](#what-a-script-mod-is) · [Getting started](#getting-started) ·
[Testing with the fake game](#testing-with-the-fake-game) · [The dev loop](#the-dev-loop) ·
[The API](#the-api) · [Worked examples](#worked-examples) · [Permissions](#permissions) ·
[When your code runs](#when-your-code-runs-phases-and-threads) · [Supporting several game builds](#supporting-several-game-builds) ·
[What a script cannot do](#what-a-script-cannot-do) · [Errors](#errors) · [Running it in the game](#running-it-in-the-game) ·
[Coming later](#coming-later)

## What a script mod is

A mod is a folder with a manifest, `mod.json`. A **script mod** also carries JavaScript: ES modules that run inside
the game, each mod in its own sandboxed interpreter, and reach the game only through the API's modules
(`import { update } from "longshot/game"`), and only with the permissions the player granted. There is no global to
reach for: what a module does not import, it does not touch. You can write the script in TypeScript and compile it,
or write plain JavaScript and skip the build step altogether.

The game never compiles TypeScript and does not need Node. Node is only for your own tools: the type checker, the
`longshot-mod` command and its fake game.

## Getting started

### The folder

```
heart-log/
  mod.json          the manifest
  main.js           the entry module (or src/main.ts, compiled to main.js)
  test/
    hearts.test.js  tests, run by longshot-mod test
```

The repository has this mod complete in [`modapi/examples/heart-log`](../../modapi/examples/heart-log): copy it to
start. [The other examples](examples.md) show timers, flags, dependencies and what each fault looks like.

### The manifest

```json
{
  "id": "local/heart-log",
  "name": "Heart Log",
  "version": "0.1.0",
  "license": "GPL-3.0-or-later",
  "api": "0.1",
  "runtime": "js",
  "entry": "main.js",
  "game": { "builds": ["*"] },
  "permissions": ["state.read"],
  "requires": ["player.state.life", "player.state.maxLife"]
}
```

| Field | What to put |
|---|---|
| `id` | `owner/name`. Before you publish, the owner is `local`; on the portal it is your account |
| `api` | The API version you wrote for: `version.api` in the game, the version of `@longshot/api` in `package.json`. The game checks it before it reads a line of your code: while the API is 0.x, a mod written for another minor version stays off, and the log and the Mods tab say so (never an import that fails) |
| `runtime`, `entry` | `"js"` and the module that runs first |
| `permissions` | What the mod needs, from the [permission table](#permissions). The player is asked for these when enabling it |
| `requires` | [Features](#supporting-several-game-builds) the mod cannot run without: on a game build that lacks one, the mod stays off and says why |

The full manifest (dependencies, settings, saves, multiplayer) is in the
[spec's section 5.2](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Spec#52-the-manifest) and
[the manifest guide](manifest.md); the fake game reads only the fields above.

### The script

```js
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

let last = null;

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

The module's top level runs once, when the mod starts: that is where you subscribe to events. After that, your code
runs only inside event callbacks, at fixed points of the game's frame ([below](#when-your-code-runs-phases-and-threads)).

Every module of the API has named exports and a default export, its namespace object: `import log from
"longshot/log"; log.info(...)` and `import { info } from "longshot/log"; info(...)` are the same function. Use
whichever reads better.

A mod imports its own files by relative path, with the extension: `import { format } from "./format.js"`. Nothing
else resolves: no `node:` modules, no bare npm names, no `longshot/...` module this API version does not have, and no
`import()`: a mod's modules are its static imports. npm libraries that are plain JavaScript can be bundled into the
mod by a build step (esbuild); the bundled script may be at most 2 MB.

### Types for TypeScript and the editor

`@longshot/api` holds `longshot.d.ts`, the whole API as TypeScript module declarations (`declare module
"longshot/game"` and the rest) with every member's permission, version and errors in its documentation. Generated
from the same schema as the game's own bindings, it cannot disagree with them. With it in `devDependencies`:

```json
{ "compilerOptions": { "types": ["@longshot/api"], "target": "ES2023", "module": "ES2022", "strict": true, "noEmit": true } }
```

and `tsc` (or your editor) marks a wrong call red before anything runs. The file is also in this repository, at
[`modapi/packages/api/longshot.d.ts`](../../modapi/packages/api/longshot.d.ts).

A field a game build can lack is typed `Opt<Feature, T>`: `T | null`, unless your manifest `requires` that feature.
`longshot-mod types` writes `longshot-env.d.ts` beside `mod.json` from its `requires`, and with it in your project
`player.state()!.life` is a `number` rather than `number | null`. Run it again when `requires` changes:

```ts
// longshot-env.d.ts, written by longshot-mod types
export {};
declare module "longshot" {
  interface RequiredFeatures {
    "player.state.life": true;
    "player.state.maxLife": true;
  }
}
```

> **Not published yet.** `@longshot/api` and `@longshot/mod-tools` are not on a package registry while the API is a
> preview, and nothing should fetch the `@longshot` scope from the public registry: nobody there owns it.
> `npm create longshot-mod` (the spec's project template) does not exist yet either. Until they are published, point
> your `package.json` at the folders of a Longshot checkout, **both** of them (the tools name the types as an optional
> peer, which npm does not install for you):
>
> ```json
> "devDependencies": {
>   "@longshot/api": "file:../Longshot/modapi/packages/api",
>   "@longshot/mod-tools": "file:../Longshot/modapi/packages/mod-tools"
> }
> ```

## Testing with the fake game

`longshot-mod test` runs your mod's tests against the **fake game**: the same API with no game behind it. Your
script sees what it would see in the game (its own realm, only the `longshot` modules to import, built-ins frozen, no
`eval`) while a test scripts the game's state and steps its frames. No game, no dump, any PC.

> **The fake game is not a sandbox.** It is built on Node's `node:vm`, which is not a security boundary: a hostile
> script can break out of its realm and do anything Node can, and your tests themselves are ordinary Node code.
> Run `longshot-mod test` on your own mods and mods you trust, as you would run any other program. The sandbox
> described [below](#what-a-script-cannot-do) is the game's, not the fake game's.

```sh
longshot-mod test              # in the mod's folder
longshot-mod test --filter hearts --echo
longshot-mod types             # writes longshot-env.d.ts from mod.json's requires
```

Without an install, from a Longshot checkout: `node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/heart-log`.
It needs Node 22 or later (a mod that uses `using` itself needs Node 24, whose JavaScript has it; TypeScript compiled
for an older target turns `using` into calls that work on 22).

A test file is `test/<anything>.test.js`. Its default export maps each test's name to a function, which gets a
fresh fake game for your mod (not started yet) and Node's `assert/strict`:

```js
export default {
  "logs the hearts once, then when they change": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.frames(3);
    game.setPlayer({ life: 10 });
    await game.frames(3);
    assert.deepEqual(game.logs.map((l) => l.text), ["hearts: 3 / 3", "hearts: 2.5 / 3"]);
  },

  "cannot subscribe without state.read": async (game, assert) => {
    game.revoke("state.read");
    await assert.rejects(game.start(), /PermissionError/);
  },
};
```

Tests run in Node, not in the mod's sandbox, so they may use anything Node has. Make up map and flag names: tests,
like everything you publish, carry nothing taken from the game's files.

### The fake game

| Call | What it does |
|---|---|
| `await game.start()` | Loads the mod: runs its entry module. `frames()` does it when you have not |
| `await game.frames(n, { dt })` | Steps `n` game frames (default 1), each firing the frame's events in order, then lets the mod's promises settle. `dt`: seconds a frame (default 1/60) |
| `game.enterMap(map, { age, timeOfDay })` | Puts Link in a map: mode `play`, and Link there (`player.state()` is no longer null) |
| `game.toTitle()` | Back to the title screen: no map, no Link, no playthrough in `storage.save` |
| `game.setState({...})` | Any of [GameState](reference.md#gamestate-record)'s fields but `frame` |
| `game.setPlayer({...})` | Any of [PlayerState](reference.md#playerstate-record)'s fields but `frame`; `position` and `velocity` may be partial. `setPlayer(null)` takes Link away |
| `game.setFlag(name, value, { kind })` | A flag, which exists from then on (`flags.get` refuses names never set). `kind` is the game's kind of flag, which decides whether a mod may write it: `"bool"` (a switch), `"int"` (a counter, the default), or `"enum"`, `"uint"`, `"float"`, `"text"` ([Writes](writes.md)) |
| `game.flag(name)` | A flag as the game holds it now, after the mod's writes. Link's `PlayerStatus.Life`, `.MaxLife` and `.CurrentRupee` are his `setPlayer` values while he is present |
| `game.writes` | Every write the mod tried: `{ frame, call, flag, before, value, result }`, `result` `"ok"` or the error's name |
| `game.setVersion({ longshot, gameBuild })` | What `version` says (before `start()`: it is the same for the whole session) |
| `game.grant(...)`, `game.revoke(...)` | Permissions. A test starts with the manifest's |
| `game.removeFeature(...)` | Makes this build lack features, to test your fallback |
| `game.saveGame(slot)`, `loadSlot(slot)`, `reload()`, `copySlot(a, b)`, `deleteSlot(slot)` | The game's save moments, for `storage.save` ([storage](storage.md#testing-it)) |
| `game.storedData(scope, slot)`, `game.seedStorage(...)`, `game.storageSnapshot()` | What a mod stored; data as an earlier version left it; the disk, for a restart (`new FakeGame({ storage })`) |
| `game.logs` | Every line the mod logged: `{ level, text, frame }` (and the game's own line when lines were dropped) |
| `game.faults`, `game.frame`, `game.time` | Callbacks that threw or ran out of time; frames and fake seconds so far |
| `new FakeGame({ strict: false })` | Count faults as the game does, stopping the mod after 3 in a minute, instead of failing the test at the first. `longshot-mod test` hands each test a strict game; make a lenient one for the same mod with `new game.constructor({ modDir: game.modDir, manifest: game.manifest, strict: false })` (or import `FakeGame` from `@longshot/mod-tools`) |

By default a callback that throws fails the test, with the mod's own stack. The fake game checks every value against
the schema both ways: an argument of the wrong type throws `ArgumentError` in your script, as in the game, and a
`setPlayer({ life: "full" })` in a test fails at once. A mod.json whose `api` is not the fake game's version is
refused before the mod's code is read, as the game refuses it.

Time limits: a round of listeners that runs over 2 s is cut off and counts as a fault named `Timeout` (and an entry
module that runs that long fails `start()`). That catches a loop that never ends; the game's own budget, 5 ms a
callback, is not enforced here (the game's is: see [Running it in the game](#running-it-in-the-game)). What it does
not do yet: workers, other mods (an `import "mod:..."` is refused), settings and UI.

## The dev loop

Planned, not yet there: `longshot-mod dev` will watch your files, type-check, build into the game's `mods` folder and
tell the running game to reload the mod, with errors and logs streamed back to the terminal; `longshot-mod lint` will
compare the permissions your code uses with those it declares; `longshot-mod pack` will make the `.lsmod` package.
Today the loop is: edit, `tsc --noEmit` if you use TypeScript, `longshot-mod test`.

## The API

The API is a few modules, each imported by name. *From the schema:*

<!-- generated:modules -->
| Module | What it is | Exports | Permission | Reference |
|---|---|---|---|---|
| `longshot` | The API itself: its version, `has()`, the error classes and the types the other modules share. | `LongshotError`, `ArgumentError`, `ContextError`, `PermissionError`, `NotAvailableError`, `UnknownNameError`, `QuotaError`, `NewerDataError`, `WriteRefusedError`, `LimitError`, `HostError`, `version`, `has` | `none` | [longshot](reference.md#longshot) |
| `longshot/game` | The game as a whole: its state, its flags, and the events of its frame. | `state`, `frame`, `update`, `flags` | `none`, `state.read`, `state.write` | [longshot/game](reference.md#longshotgame) |
| `longshot/player` | Link. | `state`, `set` | `state.read`, `state.write` | [longshot/player](reference.md#longshotplayer) |
| `longshot/log` | The mod's log. | `debug`, `info`, `warn`, `error` | `none` | [longshot/log](reference.md#longshotlog) |
| `longshot/storage` | The mod's own data (spec 9.5, 9.6): `global`, `profile` and `save`, each a `Store`. | `global`, `profile`, `save` | `storage` | [longshot/storage](reference.md#longshotstorage) |

Reserved for later versions (importing one is refused, naming why): `longshot/ui`, `longshot/ui/jsx-runtime`, `longshot/worker`.
<!-- /generated:modules -->

Every function is listed with its arguments, result, permission and errors in the [reference](reference.md).
Some conventions hold everywhere:

- **Imports, not a global.** A module's exports are the same on every game build of an API version: a function whose
  feature this build lacks is still there, and throws `NotAvailableError` when called (so an import never fails
  because of the game build).
- **Values are copies, frozen.** `game.state()` and `player.state()` return frozen records; within one game frame
  they return the same object (its `frame` field says which frame), and the next frame a new one. Keeping one keeps
  a snapshot, not a live view.
- **Nothing is a made-up 0.** Where there is no value there is `null`: `player.state()` is `null` when there is no
  Link, and a field whose feature this build lacks reads `null`.
- **Units are the game's, written down**: metres, metres a second, seconds, quarter hearts, hours of the in-game day.
  The types name them (`QuarterHearts`, `Seconds`, `Hours`), and positions and velocities are always `{ x, y, z }`.
- **Names, not numbers**: maps and flags by name. The game's files do not name its flags, so Longshot ships a name
  list the community extends.
- **Events are values.** `frame` and `update` are objects; `update.on(listener)` subscribes.
- **Room to grow.** A function that will gain options takes a trailing options record now (an event's `on(listener,
  options)`), so later options are new fields, not new arguments.
- **Nothing blocks.** Every call answers at once; anything that will have to wait (none yet) will return a Promise.
  Storage too: reads come from memory and writes reach the disk in the background ([storage](storage.md)).
- **Data is JSON's.** A [`value`](reference.md#values) (what `storage` keeps) is null, booleans, finite numbers,
  strings, lists and plain objects (`Value` in the types); anything else is refused with `ArgumentError`, never quietly
  changed.

## Worked examples

### Reading the game's state

```js
import { state } from "longshot/game";
import log from "longshot/log";

const s = state();
if (s.mode === "play")
  log.info(`in ${s.map} as ${s.age} Link, at ${s.timeOfDay?.toFixed(1)} h`);
```

`map` and `age` are `null` on the title screen, and `timeOfDay` too (or on a build without
`game.state.timeOfDay`): check before using them.

### A speedrun-style timer

Both events of a frame carry the real seconds since the previous one (`dt`). A timer that needs nothing of the
game's state can use `frame`, which needs no permission; this one counts only the time spent in play, not in menus
or loading, so it reads the state in `update`:

```js
import game from "longshot/game";
import log from "longshot/log";

let seconds = 0;
game.update.on((e) => {
  if (game.state().mode === "play")
    seconds += e.dt;
  if (e.frame % 600 === 0)
    log.info(`in play for ${seconds.toFixed(1)} s`);
});
```

### Reading a flag

```js
import { flags } from "longshot/game";
import log from "longshot/log";

if (flags.has("PlayerStatus.Life"))
  log.info("life flag:", flags.get("PlayerStatus.Life"));
```

`get` throws `UnknownNameError` (its `list` is `"flags"`, its `value` the name) for a name the build's list does not
have; `has` asks first. A switch reads 0 or 1.

### Changing the game

With the permission `state.write` as well, a mod can set a flag and Link's life and rupees, in play only and within
each flag's range ([Writes](writes.md) has the rules, the flags no mod writes, and what a write means for a save):

```js
import { update } from "longshot/game";
import player from "longshot/player";

update.on(() => {
  const p = player.state();
  if (!p || p.life === null || p.maxLife === null) return;
  if (p.life < p.maxLife) player.set({ life: p.maxLife });   // 0 to maxLife: outside it, ArgumentError (never clamped)
});
```

`player.set` and `flags.set` return `false` and write nothing outside play (a "not now", not an error). A write that is
taken is made after every mod's `update` listeners: reads within a frame see that frame's state, and the write takes
effect by the next frame.

### Stopping a subscription

```js
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";

const sub = update.on(() => {
  if ((player.state()?.rupees ?? 0) >= 100) {
    log.info("rich!");
    sub.off();            // no more calls
  }
});
```

A subscription is disposable too, so one that should last only while a block runs can be `using`:

```js
{
  using watch = update.on(check);
  // ...
}                         // off() here, however the block is left
```

When the mod is stopped (disabled, updated, reloaded), every subscription it made ends by itself.

### Logging

`log.debug`, `info`, `warn` and `error` take any number of values and join them with spaces, as `console.log` does.
Lines go to the game's log under your mod's id and to the Mods tab; `debug` lines only with dev mode on. Logging never
throws: past 100 lines a second the mod's lines are dropped and counted, and when the second is over the log says how
many were dropped. So do not log every frame. In a test, `game.logs` has them all.

## Permissions

Your manifest lists the permissions the mod needs, and the player is asked for them, in the game's own words, when
enabling it. A call without its permission throws `PermissionError`, whose `permission` names it. Each grant can be
revoked in the Mods tab, and an update that asks for more is asked about again. *From the schema:*

<!-- generated:permissions -->
| Permission | The player is told | Risk |
|---|---|---|
| `state.read` | Can see what happens in your game | low |
| `storage` | Can keep its own data on this PC | low |
| `state.write` | Can change your game and what gets saved | medium |
<!-- /generated:permissions -->

The [permission table](permissions.md) lists which members need each one. Logging, `has`, `version` and the `frame`
event need none. The spec's other permissions (actors, items, UI, the network...) arrive with the modules that use
them. What `state.write` allows, and refuses, is in [Writes](writes.md).

## When your code runs: phases and threads

The game updates its world on several threads at once. Your script never runs on those: it runs only at **serial
points** of the frame, on the game's main thread, one callback at a time and in the same order every frame. So you
never need locks, and mods cannot race each other or the game.

A frame's serial points are its **phases**. API 0.1 has one, *from the schema:*

<!-- generated:phases -->
| Phase | Thread | Where |
|---|---|---|
| `acquire` | main | The main thread's window acquire, reached once per game frame in play, menus, pause, loading and movies (Modding API Plan, S1). Frames the renderer generates do not reach it. The game's background threads (actor creation and deletion, loading, placement) keep running through it, so each service says what is consistent here. |
<!-- /generated:phases -->

and these events, in the order they fire within a frame, *from the schema:*

<!-- generated:events -->
| Event | Module | Fires | Thread | Order | Permission | Carries |
|---|---|---|---|---|---|---|
| `frame.on(listener)` | `longshot/game` | at the `acquire` phase | main | 0 | `none` | [Frame](reference.md#frame-record) |
| `save.loaded.on(listener)` | `longshot/storage` | at the `acquire` phase | main | 1 | `storage` | [SaveLoaded](reference.md#saveloaded-record) |
| `update.on(listener)` | `longshot/game` | at the `acquire` phase | main | 2 | `state.read` | [Frame](reference.md#frame-record) |
<!-- /generated:events -->

What that means for you:

- **Both events fire once per game frame**, in play, in menus, while paused, while loading and during movies. Check
  `state().mode` when you only care about play.
- **`frame` comes first, then `update`.** Use `frame` for things that only count time (timers, your own animation)
  and `update` to read the game's state. Both carry the same `{ frame, dt }`.
- **Frames the renderer generates do not count.** With frame generation or a high frame rate on, you still get one
  call per *game* frame.
- **The game's background threads** (creating and removing actors, loading, placing objects) keep running at these
  points. Each part of the API says what is consistent there; for API 0.1 everything you can read is.
- Within a phase, each event goes to every mod that subscribed, mods in load order and each mod's listeners in the
  order it subscribed, then to the next event.

## Supporting several game builds

A part of the API that depends on a hook into the game's code can be missing on a game build until that hook is
mapped for it. Such parts are **features**: a namespace, a function, an event, or a field of a record, named by its
path (`game.flags.get`, `game.update`, `player.state.life`). `has(name)` says whether one exists here, and a
manifest's `requires` keeps the mod off a build that lacks one. The list is closed: `has()` takes only these names
and throws `ArgumentError` for any other, so a typo is caught rather than read as "missing". *From the schema:*

<!-- generated:features -->
`game`, `game.flags`, `game.flags.get`, `game.flags.has`, `game.flags.set`, `game.frame`, `game.state`, `game.state.timeOfDay`, `game.update`, `log`, `log.debug`, `log.error`, `log.info`, `log.warn`, `player`, `player.set`, `player.state`, `player.state.life`, `player.state.maxLife`, `player.state.maxRupees`, `player.state.position`, `player.state.rupees`, `player.state.velocity`, `storage`, `storage.global`, `storage.global.dataVersion`, `storage.global.get`, `storage.global.has`, `storage.global.keys`, `storage.global.remove`, `storage.global.set`, `storage.global.setDataVersion`, `storage.global.usedBytes`, `storage.profile`, `storage.profile.dataVersion`, `storage.profile.get`, `storage.profile.has`, `storage.profile.keys`, `storage.profile.remove`, `storage.profile.set`, `storage.profile.setDataVersion`, `storage.profile.usedBytes`, `storage.save`, `storage.save.dataVersion`, `storage.save.get`, `storage.save.has`, `storage.save.keys`, `storage.save.loaded`, `storage.save.remove`, `storage.save.set`, `storage.save.setDataVersion`, `storage.save.slot`, `storage.save.usedBytes`
<!-- /generated:features -->

```js
import { has } from "longshot";
import { update } from "longshot/game";
import log from "longshot/log";

if (has("player.state.rupees"))
  update.on(showRupees);
else
  log.warn("this game build has no rupee count; the rupee display is off");
```

Calling a function or subscribing to an event the build lacks throws `NotAvailableError`, whose `feature` names it.
A record field whose feature is missing (such as `life` without `player.state.life`) reads `null`. Put the feature
in `requires` if your mod cannot do without it; with `longshot-mod types`, TypeScript then knows it is never `null`.

## What a script cannot do

In the game, the script runs in a sandbox with nothing but the language and the `longshot` modules. The fake game
gives your script the same environment, so a mod that reaches for more fails in your tests too, but it does not
enforce it against a mod that tries to escape (see [the warning above](#testing-with-the-fake-game)):

- no files, no network, no `process`, no `require`, no timers of the browser's or Node's kind;
- no `eval` or `new Function`, no `SharedArrayBuffer`, `Atomics` or `WebAssembly`;
- **built-in prototypes are frozen**, and so are the API's modules. Assigning over an inherited property throws: in
  an `Error` subclass, write `name = "MyError";` as a class field (or use `Object.defineProperty`) rather than
  `this.name = ...` in the constructor;
- one interpreter per mod: two mods never share an object;
- budgets: 5 ms a callback, 64 MB of heap; a mod that faults 3 times in a minute is stopped for the session and named
  ([the limits](#the-limits)).

## Errors

The API's errors are classes of the module `longshot`, so a mod tells them apart with `instanceof`. Each extends
`LongshotError` (itself an `Error`), and its `name` is its class's. *From the schema:*

<!-- generated:errors -->
| Error | When | Fields |
|---|---|---|
| `LongshotError` | What every error of the API extends (itself an `Error`). Never thrown as itself. |  |
| `ArgumentError` | An argument has the wrong type, is out of range, is missing or is one too many. The message names it. |  |
| `ContextError` | The call is not allowed where it was made, for example a game call from a worker, or from a stopped mod. |  |
| `PermissionError` | The mod does not hold the permission the call needs. The message names the permission. | `permission` |
| `NotAvailableError` | The feature does not exist in this game build (`has()` says false). The message names the feature. | `feature` |
| `UnknownNameError` | A name (a flag, a map, an item) is not in this game build's name list. | `list`, `value` |
| `QuotaError` | A `Store`'s `set` would pass its scope's quota of bytes or of keys: refused, with nothing changed (spec 9.5, 12.6). The message says how much. | `scope` |
| `NewerDataError` | The mod's stored data was written by a newer version of the mod (or a newer Longshot) than the one running: it is kept as it is and not handed to this one (Modding API spec 9.6). The message names the versions. | `scope`, `version` |
| `WriteRefusedError` | Longshot refuses this change to the game, whenever it is asked: the flag is on the deny list, or it is of a kind no mod writes (the reference's Writes). A write refused only for now (the game not in play) is not an error: the call returns false. The message says why. | `flag`, `reason` |
| `LimitError` | A limit of the sandbox was hit (Modding API Spec 12.6), for example more than 1,024 subscriptions at once. |  |
| `HostError` | Longshot broke its own promise: a value the host returned failed the API's checks. A bug in Longshot, worth reporting; any call can throw it. (Not the interpreter's own InternalError, which is what running out of memory or time looks like, and which a mod cannot catch.) |  |
<!-- /generated:errors -->

```js
import { UnknownNameError } from "longshot";
import { flags } from "longshot/game";

try {
  flags.get(name);
} catch (e) {
  if (!(e instanceof UnknownNameError)) throw e;
  // e.list === "flags", e.value === name
}
```

Each mod has its own classes (they are made in its own interpreter), so an error never crosses between two mods as
the same class. `HostError` is a bug in Longshot, not in your mod; QuickJS's own `InternalError` (out of memory, out
of time) cannot be caught at all.

## Running it in the game

Put the mod's folder in the game's `mods` folder (as `mods/<owner>/<name>/`, or anywhere a mod may be), or its package
(a `.lsmod`, or a `.zip` with `mod.json` at its root). The game finds it at its next start and gives it a row in the
Insert menu's Mods tab under its id. Then:

1. **It is off until you turn it on.** A mod found for the first time stays off until the player has seen what it asks
   for. Turn it on in the Mods tab (or in `mods.json`); like every mod switch, it applies at the next start.
2. **Its dependencies are resolved** as [the manifest guide](manifest.md#how-the-resolver-decides) says: a mod that
   does not load is named in the log (`mods: <id>: not loaded: ...`) and in its Mods tab row, with the reason code.
   A mod written for another API version is one of them (`api`): it never gets as far as an import.
3. **Its permissions must be granted.** The game will ask for them in its own window; that window is not built yet, so
   until it is, a grant is written by hand in `mods.json`, in the mod's entry:

   ```json
   { "mods": [ { "id": "local/heart-log", "enabled": true, "granted": ["state.read"] } ] }
   ```

   A mod whose `permissions` are not all granted does not start, and the log and its Mods tab row say which are
   missing. `optionalPermissions` are granted the same way, or not at all. A permission named in `granted` but not in
   the manifest is not given.
4. **A package is unpacked** once into the game folder's `modcache/packages/<sha256>`, with every check of
   [packages](packages.md); a folder mod is read where it is. A folder wins over a package of the same id.
5. **From the first frame**, one mod a frame in load order, the game makes the mod's interpreter on its main thread and
   runs the entry module; the log
   says `script runtime: started <id> <version>`, or why it did not start (the module threw, an import failed, it ran
   too long). From then on its callbacks run at the frame's serial point, mods in load order.

Lines your mod logs go to the game's log as `mod runtime: <id>: <text>` (one line each: control characters become
spaces). `log.debug` lines are not shown until dev mode exists. There is no hot reload yet: a change to a mod, or a
switch in the Mods tab, applies at the next start.

### The limits

| Limit | What happens past it |
|---|---|
| 64 MB of heap a mod | The allocation fails with an out-of-memory error the script cannot catch: the callback faults |
| 5 ms a callback | Interrupted at the interpreter's next check (every 10,000 steps), uncatchable; a fault. Regular expressions are interrupted too. Most other built-ins and the API's own code are not checked while they run: a callback that ran past 5 ms inside one (a large sort, maths on a huge BigInt) is counted as a fault when it returns, and the frame it ran in is that much late. BigInts can be up to a million bits, and converting one that size to text takes seconds: keep them small |
| 4,194,304 elements for `Array.prototype` methods | The engine's array methods do not check the clock while they walk a length, so a length above this (an array-like `{ length: 2 ** 53 - 1 }`, or `a.length = 2 ** 32 - 1`) throws `RangeError` before they start. A mutating method (`reverse`, `splice`, `sort`...) called on an object whose `length` is not a plain number of its own throws `TypeError` |
| Promise jobs | Run after the callback that queued them, within its 5 ms; what is left when the time is up stays queued for the mod's next callback, and the call counts as a fault |
| 2 ms of one mod's script in a frame | Warned about in the log, at most every 10 seconds |
| 8 ms of one mod's script in a frame | A fault |
| 4 ms of every mod's script together in a frame | Warned about in the log |
| 3 faults in a minute | The mod is stopped for the session: its subscriptions end, its interpreter is freed, and the log and the Mods tab say why |
| 1 s for the entry module, its imports included | The mod does not start |
| 100 log lines a second | The rest of that second's lines are dropped and counted; the log says how many once the second is over. Nothing is thrown |
| 1,024 subscriptions at once | `LimitError` is thrown (a slot freed by `off()` is used again) |

A fault is a callback that threw, was interrupted, ran out of memory or left a rejected promise that nothing handled.
One faulting callback does not stop the others, and does not stop the mod until the third in a minute.

## Coming later

The [spec](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Spec) describes the whole API; each
module arrives when the game service under it exists. In rough order: settings and `longshot/ui` (HUD, windows, a
settings page) in the rest of milestone M4 (`longshot/storage` is here: [storage](storage.md)); data rules, items,
actors, content, input, the camera and the network in M7 (writing flags and Link's values is here: [writes](writes.md));
multiplayer in M9; graphics in M10. Workers, when they come, import only `longshot/worker`. Later and additive: `once()`
and filters on events. How the API is put together, for people working on Longshot itself, is in [The API
schema](api-schema.md).
